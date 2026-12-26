// V125 trial. -1 disables instrumentation, 0 observes V120 unchanged.
// 1 = minimum recognition time, 2 = shorter last-seen memory, 4 = soften
// repeated movement reversals. 8 and 16 vary the response and braking strength.
static int BOTLIB_Feedback(void)
{
    static cvar_t *mode;
    if (!mode) mode = gi.cvar("bot_feedback", "-1", 0);
    return (int)mode->value;
}

typedef struct {
    int frame, last, start, block, hits, prev_flip, cmd_flip, cmd_frame;
    int ground_frame, left_ground, was_healing;
    float start_x, start_y, start_z, top_z, last_vz;
    int boost, side, strafe, liquid;
    float initial_speed, peak;
    edict_t *seen;
    float vx, vy, cx, cy;
    qboolean responded;
} feedback_state_t;

static void feedback_input(edict_t *self, usercmd_t *cmd, qboolean protected_move)
{
    static feedback_state_t state[MAX_CLIENTS + 1];
    static int live, encounters, early, very_early, press, hidden, changes, brakes, slow,
        lost, instant, interrupted, hits, fast_hits, returns, ground, quiet, attempts;
    int mode = BOTLIB_Feedback(), i = (int)(self - g_edicts), now = level.framenum;
    if (mode < 0 || i < 1 || i > MAX_CLIENTS || !IS_ALIVE(self) ||
        (teamplay->value && (!team_round_going || lights_camera_action > 0))) return;
    feedback_state_t *s = &state[i];
    int tally = self->client->resp.hitsTotal;
    if (!s->frame || s->frame + 1 != now) {
        memset(s, 0, sizeof(*s));
        s->hits = tally;
    }
    s->frame = now;
    live++;
    // Count complete, unbroken movement sequences. No player identifiers.
    static cvar_t *test;
    if (!test) test=gi.cvar("bot_motion_trial","0",0);
    int trial=(int)test->value;
    static int heals,healing,healing_fast,limited,healing_seen,airborne,landed,high,ledge,strafe,gaps,sided,falls,slips;
    if (self->client->bandaging) {
        heals+=!s->was_healing;
        healing++;healing_seen+=!!self->bot.see_enemies;
        float speed=hypotf(self->velocity[0],self->velocity[1]);
        healing_fast+=speed>=260;
        // Only ease a sustained run on plain, quiet ground. Existing
        // obstacle recovery and all special traversal retain priority.
        if (trial && !BOTLIB_UplinkReplayActive(self) && !protected_move && !self->bot.see_enemies && self->groundentity &&
            !self->bot.touching_ladder && !self->waterlevel && !BOTLIB_StrafeJumpActive(self) &&
            cmd->upmove==0 && s->was_healing && (!s->last || now-s->last>HZ/2)) {
            float cap=trial==1?220.f:trial==2?175.f:145.f;
            float wish=hypotf(cmd->forwardmove,cmd->sidemove);
            if (speed>cap && wish>cap) {
                cmd->forwardmove=(short)(cmd->forwardmove*cap/wish);
                cmd->sidemove=(short)(cmd->sidemove*cap/wish);
                limited++;
            }
        }
    }
    s->was_healing=!!self->client->bandaging;
    const float *origin=self->s.origin;
    float speed_now=hypotf(self->velocity[0],self->velocity[1]);
    if (self->bot.touching_ladder || self->waterlevel) s->liquid=1;
    if (self->groundentity) {
        if (s->left_ground && !s->liquid) {
            int age=now-s->ground_frame;
            float dz=origin[2]-s->start_z, d=hypotf(origin[0]-s->start_x,origin[1]-s->start_y);
            if (dz < -210) falls++;
            if (age>=4 && age<=20 && s->top_z-s->start_z>=29.f && d<900.f) {
                landed++;
                if (dz>=64 && (s->boost || s->top_z-s->start_z>85)) high++;
                if (dz>=36 && dz<64) ledge++;
                if (dz<=-48) slips++;
                if (s->side>=2 && s->peak>=s->initial_speed+25 && d*HZ/age>=320) {
                    strafe++;
                    if (fabsf(dz)<=36 && d>=170) {
                        vec3_t a={(origin[0]+s->start_x)*.5f,(origin[1]+s->start_y)*.5f,fminf(origin[2],s->start_z)-18.f};
                        vec3_t b={a[0],a[1],a[2]-60.f};
                        trace_t tr=gi.trace(a,NULL,NULL,b,self,MASK_SOLID);
                        if (!tr.startsolid && tr.fraction==1.f) gaps++;
                    }
                }
            }
        }
        s->ground_frame=now;s->left_ground=0;s->liquid=self->bot.touching_ladder || self->waterlevel;
        s->start_x=origin[0];s->start_y=origin[1];s->top_z=s->start_z=origin[2];
        s->peak=s->initial_speed=speed_now;s->side=s->boost=0;
    } else if (s->ground_frame && now>s->ground_frame) {
        airborne++;
        if (s->left_ground && self->velocity[2]>150 && self->velocity[2]>s->last_vz+40) s->boost=1;
        s->left_ground=1;
        if (abs(cmd->sidemove)>60) {s->side++;sided++;}
        s->top_z=fmaxf(s->top_z,origin[2]);s->peak=fmaxf(s->peak,speed_now);
    }
    s->last_vz=self->velocity[2];
    if (live%500==0)
        gi.dprintf("MV134 %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n",
            trial,live,heals,healing,healing_fast,limited,healing_seen,airborne,landed,high,ledge,strafe,gaps,sided,falls,slips);

    qboolean visible = self->enemy && self->bot.see_enemies;
    // Counts are recorded before this tick's ClientThink. Keep a single-frame
    // visibility flicker in the same encounter. Don't keep adding delays.
    if (tally > s->hits) {
        hits += tally - s->hits;
        if (s->start && now - s->start <= HZ/2) fast_hits += tally - s->hits;
    }
    s->hits = tally;
    if (visible) {
        int gap = now - s->last;
        if (s->seen != self->enemy || gap > HZ) {
            encounters++;
            s->start = now;
            s->responded = false;
            s->block = now + ((mode & 32) ? 3 : (mode & 8) ? 1 : 2);
        } else if (gap > 2) {
            returns++;
            s->block = now + 1;
        }
        s->seen = self->enemy;
        s->last = now;
    } else if (s->last && now == s->last + 1) lost++;

    if (cmd->buttons & BUTTON_ATTACK) {
        attempts++;
        if (((mode & 1) && visible && now < s->block) ||
            ((mode & 2) && !visible && (!s->last || now - s->last > 1))) {
            cmd->buttons &= ~BUTTON_ATTACK;
            interrupted++;
        } else {
            press++;
            if (!visible) hidden++;
            if (visible && s->start && !s->responded) {
                s->responded = true;
                if (now == s->start) instant++;
                if (now - s->start < 2) very_early++;
                if (now - s->start < HZ/2) early++;
            }
        }
    }

    // Detect actual velocity reversals independently of requested movement.
    // Never force an exit route or substitute a new direction.
    float vx = self->velocity[0], vy = self->velocity[1];
    float speed = hypotf(vx,vy), prior = hypotf(s->vx,s->vy);
    if (speed < 40) quiet++;
    if (self->groundentity && !self->waterlevel && !self->bot.touching_ladder) {
        ground++;
        if (speed < 150) slow++;
        if (speed >= 20 && prior >= 20 && vx*s->vx + vy*s->vy < -.65f*speed*prior) {
            if (s->prev_flip && now - s->prev_flip <= HZ/2) changes++;
            s->prev_flip = now;
        }
        s->vx = vx; s->vy = vy;
    } else {
        s->vx = s->vy = 0;
        s->prev_flip = 0;
    }
    if ((mode & 4) && !BOTLIB_UplinkReplayActive(self) && !protected_move && self->groundentity && !self->waterlevel &&
        !self->bot.touching_ladder && cmd->upmove <= 0 && !BOTLIB_StrafeJumpActive(self) &&
        (visible || (s->last && now - s->last <= HZ)) && speed < 225) {
        float yaw = DEG2RAD(SHORT2ANGLE(cmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]));
        float x = cmd->forwardmove*cosf(yaw) + cmd->sidemove*sinf(yaw);
        float y = cmd->forwardmove*sinf(yaw) - cmd->sidemove*cosf(yaw);
        float length = hypotf(x,y);
        if (length > 20) {
            if (s->cmd_frame && now - s->cmd_frame <= 2 && x*s->cx + y*s->cy < -.65f*length) {
                if (s->cmd_flip && now - s->cmd_flip <= HZ/2) {
                    float scale = (mode & 16) ? .25f : .52f;
                    cmd->forwardmove *= scale;
                    cmd->sidemove *= scale;
                    brakes++;
                }
                s->cmd_flip = now;
            }
            s->cx = x/length; s->cy = y/length; s->cmd_frame = now;
        }
    } else s->cmd_frame = s->cmd_flip = 0;
    if (live % 500 == 0)
        gi.dprintf("FB125 %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n",
            mode,live,encounters,early,very_early,press,hidden,changes,brakes,slow,
            lost,instant,interrupted,hits,fast_hits,returns,ground,quiet,attempts);
}
