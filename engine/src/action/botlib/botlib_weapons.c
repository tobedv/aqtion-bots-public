#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"



// Returns how much ammunition is loaded/chambered in a weapon -- this is *NOT* spare ammo
int BOTLIB_CheckWeaponLoadedAmmo(edict_t* self, int item_num)
{
	switch (item_num)
	{
		case MK23_NUM:
			return self->client->mk23_rds;
		case DUAL_NUM:
			return self->client->dual_rds;
		case MP5_NUM:
			return self->client->mp5_rds;
		case M4_NUM:
			return self->client->m4_rds;
		case M3_NUM:
			return self->client->shot_rds;
		case HC_NUM:
			return self->client->cannon_rds;
		case SNIPER_NUM:
			return self->client->sniper_rds;
		case KNIFE_NUM:
		case GRENADE_NUM:
			return self->client->inventory[ITEM_INDEX(FindItemByNum(item_num))];
		default:
			return 0;
	}

	return 0;
}

// 
qboolean BOTLIB_ChangeSpecialWeapon(edict_t* self, int item_num)
{
	if (BOTLIB_NadeBar(self, item_num))
		return false;
	if (BOTLIB_NadeHands(self))
		return true;
	int			ammo_index;
	gitem_t*	ammo_item;
	qboolean	loaded = true;
	qboolean	clips = true;

	gitem_t* item = FindItemByNum(item_num);

	// Check if weapon is in inventory
	if (self->client->inventory[ITEM_INDEX(item)] == 0)
		return false;

	// Do we have spare ammo
	if (item->ammo)
	{
		ammo_item = FindItem(item->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < 1)
			clips = false;
		else
			clips = true;
	}

	// Check loaded ammo
	if (BOTLIB_CheckWeaponLoadedAmmo(self, item_num) == 0)
		loaded = false;


	// see if we're already using it
	if (item == self->client->weapon)
	{
		if (!loaded && !clips) // Drop weapon if we've got no ammo
		{
			DropSpecialWeapon(self);
			return false;
		}
		else if (!loaded) // Reload if we've got spare ammo
		{
			BOTLIB_Reload(self);
			//Cmd_New_Reload_f(self);
			return true;
		}
		else
			return true; // Nothing to do, weapon is good to go
	}

	// No ammo
	if (!loaded && !clips)
	{
		DropSpecialWeapon(self);
		return false;
	}

	// Change to this weapon
	self->client->newweapon = item;
	ChangeWeapon(self);
	return true;
}

// Bot checks its weapons: reload, drop empty, or change weapon... before encountering an enemy
void BOTLIB_ReadyWeapon(edict_t* self)
{
	if (BOTLIB_NadeHands(self))
		return;
	// Limit how often this is called
	if (self->bot.last_weapon_change_time > level.framenum)
		return;
	if (bot_aim->value && self->bot.aim.oa_state != 0)
		return; // the out-of-ammo decision owns the weapon
	self->bot.last_weapon_change_time = level.framenum + 6 * HZ;
	//Com_Printf("%s %s [%d]\n", __func__, self->client->pers.netname, level.framenum);

	/*
	// Random chance to pull out grenades
	if ((rand() % 20) == 0 && BOTLIB_ChangeSpecialWeapon(self, GRENADE_NUM)) //ACEIT_ChangeWeapon(self, FindItemByNum(GRENADE_NUM)))
	{
		self->client->pers.grenade_mode = 2;
		return;
	}
	if (self->client->weapon == FindItemByNum(GRENADE_NUM))
		return;


	// Random chance to just use knives
	if ((rand() % 20) == 0 && (INV_AMMO(self, KNIFE_NUM) >= 2) && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
	{
		self->client->pers.knife_mode = 1; // Throwing knives
		return;
	}
	if (self->client->weapon == FindItemByNum(KNIFE_NUM))
		return;
	*/


	if (BOTLIB_ChangeSpecialWeapon(self, SNIPER_NUM)) return;

	if (INV_AMMO(self, LASER_NUM))
	{
		if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return;
		if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return;
	}

	if (BOTLIB_ChangeSpecialWeapon(self, HC_NUM)) return;
	if (BOTLIB_ChangeSpecialWeapon(self, M3_NUM)) return;
	if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return;
	if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return;
	if (BOTLIB_ChangeSpecialWeapon(self, DUAL_NUM)) return;
	if (BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return;
}

// Out-of-ammo decision (bot_aim). Made once when the primary clip runs dry and
// only revisited when the situation key changes: close enemy appears/leaves,
// pistol or knives run out. Pistol and knife are held through the fight.
void Drop_Weapon(edict_t* ent, gitem_t* item);

enum { BOTLIB_OA_NONE, BOTLIB_OA_RELOAD, BOTLIB_OA_PISTOL, BOTLIB_OA_KNIFE, BOTLIB_OA_PICKUP, BOTLIB_OA_DRY };
static const char *oa_names[] = { "none", "reload", "pistol", "knife", "pickup", "pistol (no mags)" };

const char* BOTLIB_DryName(const edict_t* self)
{
	static const char *const name[] = { "choice", "back-to-reload", "empty", "empty", "loot", "all-empty" };
	const int st = self->bot.aim.oa_state;
	return st >= 0 && st < 6 ? name[st] : name[0];
}

static qboolean BOTLIB_OA_Switch(edict_t* self, int num, qboolean force)
{
	gitem_t *item = FindItemByNum(num);
	if (!self->client->inventory[ITEM_INDEX(item)])
		return false;
	if (self->client->weapon == item)
		return true;
	// bot_empty 1: an empty gun is put away as a player does it, without a wait for its next state
	if (self->client->weaponstate != WEAPON_READY && !(self->client->weaponstate == WEAPON_END_MAG && (BOTLIB_EmptyBits(self) & 1)))
		return false;
	if (!force && self->bot.aim.last_switch_frame + (int)(1.5f * HZ) > level.framenum)
		return false;
	if (bot_debug->value)
		gi.dprintf("%s SWITCH %s -> %s (state %d, rounds %d, oa %d)\n", self->client->pers.netname, self->client->weapon ? self->client->weapon->pickup_name : "none", item->pickup_name,
			self->client->weaponstate, self->client->weapon ? BOTLIB_CheckWeaponLoadedAmmo(self, self->client->weapon->typeNum) : 0, self->bot.aim.oa_state);
	self->bot.aim.last_switch_frame = level.framenum;
	self->client->newweapon = item;
	ChangeWeapon(self);
	return true;
}

static qboolean BOTLIB_OA_Usable(edict_t* self, int num)
{
	gitem_t *item = FindItemByNum(num);
	if (!self->client->inventory[ITEM_INDEX(item)])
		return false;
	return BOTLIB_CheckWeaponLoadedAmmo(self, num) > 0;
}

static int BOTLIB_OA_Pistol(edict_t* self)
{
	if (bot_pistolswitch->value && BOTLIB_OA_Usable(self, MK23_NUM)) return MK23_NUM;
	if (BOTLIB_OA_Usable(self, DUAL_NUM)) return DUAL_NUM;
	if (BOTLIB_OA_Usable(self, MK23_NUM)) return MK23_NUM;
	return 0;
}

// bot_empty 1: every gun is dry but the pistol has a magazine left. BOTLIB_OA_Pistol does not see it, and the knife that
// was taken instead kept BOTLIB_Reload shut
static qboolean BOTLIB_OA_LastMag(edict_t* self)
{
	gitem_t *item = FindItemByNum(MK23_NUM);
	return (BOTLIB_EmptyBits(self) & 1) && self->client->inventory[ITEM_INDEX(item)] && self->client->inventory[ITEM_INDEX(FindItem(item->ammo))] > 0;
}

// A spawned (full rounds) weapon of the same or a better type, close and in line of sight
static edict_t* BOTLIB_OA_FindWeapon(edict_t* self, int primary)
{
	int base = 1 + game.maxclients + BODY_QUEUE_SIZE;
	edict_t *ent = g_edicts + base, *best = NULL;
	float bestd = 300;
	for (int i = base; i < globals.num_edicts; i++, ent++)
	{
		if (!ent->inuse || !ent->item || ent->solid == SOLID_NOT) continue;
		if (ent->spawnflags & DROPPED_ITEM) continue; // dropped weapons carry no rounds
		int t = ent->typeNum;
		if (t != primary && !(t == M4_NUM && (primary == MP5_NUM || primary == M3_NUM || primary == HC_NUM)) &&
			!(t == MP5_NUM && (primary == M3_NUM || primary == HC_NUM)))
			continue;
		float d = VectorDistance(self->s.origin, ent->s.origin);
		if (d >= bestd) continue;
		trace_t tr = gi.trace(self->s.origin, NULL, NULL, ent->s.origin, self, MASK_PLAYERSOLID);
		if (tr.fraction < 1.0f) continue;
		bestd = d;
		best = ent;
	}
	return best;
}

static qboolean BOTLIB_OA_PickupTick(edict_t* self, qboolean threat)
{
	edict_t *cand = self->bot.aim.oa_item;
	if (!cand || !cand->inuse || cand->solid == SOLID_NOT || threat || level.framenum > self->bot.aim.oa_pickup_until)
	{
		if (bot_debug->value)
			gi.dprintf("%s pickup %s\n", self->client->pers.netname, (cand && cand->inuse && cand->solid == SOLID_NOT) ? "done" : "abandoned");
		self->bot.aim.oa_state = BOTLIB_OA_NONE;
		self->bot.aim.oa_key = -1;
		self->bot.aim.oa_item = NULL;
		self->bot.aim.oa_pickup_next = level.framenum + 8 * HZ;
		self->bot.get_item = NULL;
		return false;
	}
	float d = VectorDistance(self->s.origin, cand->s.origin);
	int band = INV_AMMO(self, BAND_NUM) ? 1 : 0;
	if (self->client->unique_weapon_total >= unique_weapons->value + band)
	{
		gitem_t *hold = FindItemByNum(self->bot.aim.oa_hold);
		if (d < 110 && hold && self->client->inventory[ITEM_INDEX(hold)] && self->client->weaponstate == WEAPON_READY)
			Drop_Weapon(self, hold);
	}
	if ((self->bot.state == BOT_MOVE_STATE_NAV || self->bot.state == BOT_MOVE_STATE_NONE) && self->bot.aim.oa_pickup_next <= level.framenum)
	{
		int type = cand->typeNum;
		self->bot.aim.oa_pickup_next = level.framenum + 1 * HZ;
		BOTLIB_LocateFloorItem(self, &type, 1);
	}
	return true;
}

static void BOTLIB_OA_Log(edict_t* self, int state, int primary, float dist)
{
	if (bot_debug->value)
		gi.dprintf("%s %s out of ammo: %s (enemy %s %.0fu)\n", self->client->pers.netname,
			FindItemByNum(primary)->pickup_name, oa_names[state], self->bot.see_enemies ? "visible" : "none", dist);
}

// Primary has no rounds. Returns true when the weapon logic is handled.
static void BOTLIB_OA_Dry(edict_t* self, int primary, qboolean has_clips)
{
	edict_t *en = self->enemy;
	float dist = (en && en->inuse) ? VectorDistance(self->s.origin, en->s.origin) : 99999;
	qboolean threat = self->bot.see_enemies && en && en->inuse && (dist <= (primary == SNIPER_NUM ? 500 : 300) || (dist <= 800 && infront(en, self)));
	if (threat)
		self->bot.aim.oa_threat_frame = level.framenum;
	qboolean sticky = threat || (self->bot.aim.oa_threat_frame && level.framenum - self->bot.aim.oa_threat_frame < 3 * HZ);
	int pistol = BOTLIB_OA_Pistol(self);
	if (!pistol && !has_clips && BOTLIB_OA_LastMag(self))
	{
		if (self->bot.aim.oa_state != BOTLIB_OA_PISTOL)
			BOTLIB_OA_Log(self, BOTLIB_OA_PISTOL, primary, dist);
		BOTLIB_WeapEmptyEnd(self);
		self->bot.aim.oa_state = BOTLIB_OA_PISTOL;
		self->bot.aim.oa_key = -1;
		self->bot.aim.oa_hold = primary;
		BOTLIB_OA_Switch(self, MK23_NUM, true);	// BOTLIB_Reload loads it
		return;
	}
	int knives = INV_AMMO(self, KNIFE_NUM);
	int key = (sticky ? 1 : 0) | (pistol ? 2 : 0) | (knives ? 4 : 0) | (has_clips ? 8 : 0) | (dist < 300 ? 16 : 0);
	// bot_pistolswitch: humans reload a dry primary near an enemy (pistol on ~5% of
	// emptied M4 mags in such spots, bots ~30%), so with mags left only an enemy in the
	// bot's face, facing it with a loaded gun, is worth the pistol; once drawn it is
	// held while the threat lasts, as without the cvar (#308)
	int *state = &self->bot.aim.oa_state;
	qboolean calm = false;
	if (bot_pistolswitch->value && has_clips && sticky && *state != BOTLIB_OA_PISTOL && *state != BOTLIB_OA_KNIFE)
	{
		calm = !(threat && dist <= 200 && infront(self, en) && infront(en, self) &&
			(!en->client || en->client->weaponstate != WEAPON_RELOADING));
		key |= calm ? 0 : 32;
	}

	// bot_weap 1: with an enemy in sight the empty spell goes as people's do at that distance (reload now or the pistol)
	const int wch = ((has_clips || (BOTLIB_EmptyBits(self) & 1)) && *state != BOTLIB_OA_PICKUP) ? BOTLIB_WeapEmpty(self, primary, pistol != 0, sticky, has_clips) : 0;
	if (wch)
	{
		const int ns = wch == 3 ? BOTLIB_OA_KNIFE : wch == 2 ? BOTLIB_OA_PISTOL : BOTLIB_OA_RELOAD;
		if (ns != *state)
			BOTLIB_OA_Log(self, ns, primary, dist);
		*state = ns;
		self->bot.aim.oa_key = -1;	// the usual rule draws its own state afresh when this one lets go
		self->bot.aim.oa_hold = primary;
		if (wch == 3)
			self->client->pers.knife_mode = 1;
		if (wch == 1 || BOTLIB_EmptyHand(self))
			BOTLIB_OA_Switch(self, wch == 3 ? KNIFE_NUM : wch == 2 ? pistol : primary, true);
		return;
	}

	if (*state == BOTLIB_OA_PICKUP)
	{
		if (BOTLIB_OA_PickupTick(self, threat))
			return;
	}
	else if (*state == BOTLIB_OA_NONE || key != self->bot.aim.oa_key)
	{
		int ns;
		self->bot.aim.oa_key = key;
		self->bot.aim.oa_hold = primary;
		if (calm)
			ns = BOTLIB_OA_RELOAD;
		else if (sticky)
		{
			if (knives && dist < 300 && (!pistol || (knives >= 3 && (rand() & 1)))) ns = BOTLIB_OA_KNIFE;
			else if (pistol) ns = BOTLIB_OA_PISTOL;
			else if (knives && dist < 500) ns = BOTLIB_OA_KNIFE;
			else if (has_clips) ns = BOTLIB_OA_RELOAD;
			else if (knives) ns = BOTLIB_OA_KNIFE;
			else ns = BOTLIB_OA_DRY;
		}
		else
		{
			edict_t *w = (self->bot.aim.oa_pickup_next <= level.framenum && !BOTLIB_LootOn(self)) ? BOTLIB_OA_FindWeapon(self, primary) : NULL;
			if (w)
			{
				ns = BOTLIB_OA_PICKUP;
				self->bot.aim.oa_item = w;
				self->bot.aim.oa_pickup_until = level.framenum + 6 * HZ;
				self->bot.aim.oa_pickup_next = 0;
			}
			else if (has_clips) ns = BOTLIB_OA_RELOAD;
			else ns = pistol ? BOTLIB_OA_DRY : (knives ? BOTLIB_OA_KNIFE : BOTLIB_OA_DRY);
		}
		if (ns != *state)
			BOTLIB_OA_Log(self, ns, primary, dist);
		*state = ns;
		if (ns == BOTLIB_OA_PICKUP)
			return;
	}

	switch (*state)
	{
	case BOTLIB_OA_RELOAD:
		BOTLIB_OA_Switch(self, primary, true);
		break;
	case BOTLIB_OA_PISTOL:
	case BOTLIB_OA_DRY:
		if (pistol) BOTLIB_OA_Switch(self, pistol, true);
		else if (knives) { self->client->pers.knife_mode = 0; BOTLIB_OA_Switch(self, KNIFE_NUM, true); }
		break;
	case BOTLIB_OA_KNIFE:
		self->client->pers.knife_mode = 1; // thrown, faster than closing in to slash
		BOTLIB_OA_Switch(self, KNIFE_NUM, true);
		break;
	}
}

// Choose the best weapon for the situation
// Weapon discipline (bot_aim): the primary weapon is used until it is out of
// ammo, then the out-of-ammo decision picks reload / pistol / knife / pickup.
static qboolean BOTLIB_ChooseWeaponPrimary(edict_t* self)
{
	static const int primaries[] = { SNIPER_NUM, M4_NUM, MP5_NUM, M3_NUM, HC_NUM };
	int primary = 0;
	if (self->client->pers.chosenWeapon)
		for (int i = 0; i < 5; i++)
			if (self->client->pers.chosenWeapon == FindItemByNum(primaries[i]) && self->client->inventory[ITEM_INDEX(FindItemByNum(primaries[i]))])
				primary = primaries[i];
	if (!primary)
		for (int i = 0; i < 5 && !primary; i++)
			if (self->client->inventory[ITEM_INDEX(FindItemByNum(primaries[i]))])
				primary = primaries[i];

	// bot_loot 4: with two guns the one with rounds, whichever was chosen at the start
	if (primary && BOTLIB_LootOn(self) && BOTLIB_CheckWeaponLoadedAmmo(self, primary) <= 0 &&
		!(FindItemByNum(primary)->ammo && self->client->inventory[ITEM_INDEX(FindItem(FindItemByNum(primary)->ammo))] > 0))
		for (int i = 0; i < 5; i++)
			if (BOTLIB_OA_Usable(self, primaries[i]))
			{
				primary = primaries[i];
				break;
			}

	if (self->client->weaponstate == WEAPON_DROPPING || self->client->weaponstate == WEAPON_BUSY || self->client->weaponstate == WEAPON_RELOADING)
		return true;

	if (self->bot.aim.oa_state == BOTLIB_OA_PICKUP && !primary)
	{
		BOTLIB_OA_PickupTick(self, false);
		return self->client->weapon != NULL;
	}

	if (primary)
	{
		gitem_t *item = FindItemByNum(primary);
		qboolean has_rounds = BOTLIB_CheckWeaponLoadedAmmo(self, primary) > 0;
		if (has_rounds && (BOTLIB_EmptyBits(self) & 2))
		{
			// bot_empty 2: his player's change before the rifle is empty
			edict_t *en = self->enemy;
			const int pistol = BOTLIB_OA_Pistol(self);
			const int low = BOTLIB_EmptyLow(self, primary, BOTLIB_CheckWeaponLoadedAmmo(self, primary),
				(en && en->inuse) ? VectorDistance(self->s.origin, en->s.origin) : 700.f, pistol != 0);
			if (low)
			{
				if (low == 3)
					self->client->pers.knife_mode = 1;
				BOTLIB_OA_Switch(self, low == 3 ? KNIFE_NUM : pistol, true);
				return true;
			}
		}
		else if (primary == SNIPER_NUM && bot_aim->value && has_rounds && BOTLIB_CheckWeaponLoadedAmmo(self, primary) <= 2)
		{
			// Nearly empty rifle with an enemy close: the pistol does the close work
			edict_t *en = self->enemy;
			if (self->bot.see_enemies && en && en->inuse && VectorDistance(self->s.origin, en->s.origin) < 500.f)
				self->bot.aim.oa_threat_frame = level.framenum;
			int pistol = BOTLIB_OA_Pistol(self);
			const qboolean sl_threat = self->bot.aim.oa_threat_frame && level.framenum - self->bot.aim.oa_threat_frame < 3 * HZ;
			// bot_weap 2: the pistol at people's rate for the rounds left and the enemy's distance, not every time
			const qboolean sl_go = !(BOTLIB_WeapBitsOf(self) & 2) ? sl_threat :
				BOTLIB_WeapSnLow(self, BOTLIB_CheckWeaponLoadedAmmo(self, primary),
					(self->bot.see_enemies && en && en->inuse) ? VectorDistance(self->s.origin, en->s.origin) : -1.f, sl_threat);
			if (pistol && sl_go)
			{
				if (self->client->weapon != FindItemByNum(pistol) && bot_debug->value)
					gi.dprintf("%s SSG low (%d), enemy close: pistol\n", self->client->pers.netname, BOTLIB_CheckWeaponLoadedAmmo(self, primary));
				BOTLIB_OA_Switch(self, pistol, false);
				return true;
			}
		}
		qboolean has_clips = item->ammo && self->client->inventory[ITEM_INDEX(FindItem(item->ammo))] > 0;
		if (has_rounds)
		{
			BOTLIB_WeapEmptyEnd(self);
			if (self->bot.aim.oa_state != BOTLIB_OA_NONE && bot_debug->value)
				gi.dprintf("%s %s rearmed (%s resolved)\n", self->client->pers.netname, item->pickup_name, oa_names[self->bot.aim.oa_state]);
			self->bot.aim.oa_state = BOTLIB_OA_NONE;
			self->bot.aim.oa_key = -1;
			if (self->client->weapon != item)
				BOTLIB_OA_Switch(self, primary, false);
			return true;
		}
		BOTLIB_OA_Dry(self, primary, has_clips);
		return self->client->weapon != NULL;
	}
	self->bot.aim.oa_state = BOTLIB_OA_NONE;
	int pistol = BOTLIB_OA_Pistol(self);
	if (!pistol && self->client->inventory[ITEM_INDEX(FindItemByNum(MK23_NUM))] && self->client->inventory[ITEM_INDEX(FindItem(FindItemByNum(MK23_NUM)->ammo))] > 0)
		pistol = MK23_NUM; // empty but has mags: reload it
	if (pistol)
	{
		BOTLIB_OA_Switch(self, pistol, false);
		return true;
	}
	if (self->client->weapon != FindItemByNum(KNIFE_NUM) && self->client->inventory[ITEM_INDEX(FindItemByNum(KNIFE_NUM))])
	{
		self->client->pers.knife_mode = 0; // slashing
		BOTLIB_OA_Switch(self, KNIFE_NUM, false);
	}
	return self->client->weapon != NULL;
}

qboolean BOTLIB_ChooseWeapon(edict_t* self)
{
	if (BOTLIB_NadeHands(self))
		return true;
	if (bot_aim->value)
	{
		gitem_t *w = self->client->weapon;
		qboolean dry = w && w->typeNum >= MP5_NUM && w->typeNum <= SNIPER_NUM && BOTLIB_CheckWeaponLoadedAmmo(self, w->typeNum) == 0;
		dry = dry || self->bot.aim.oa_state != BOTLIB_OA_NONE || BOTLIB_EmptyWatch(self);
		if (self->bot.last_weapon_change_time > level.framenum && !dry)
			return true;
		self->bot.last_weapon_change_time = level.framenum + (dry ? HZ / 5 : 1 * HZ);
		return BOTLIB_ChooseWeaponPrimary(self);
	}
	// Limit how often this is called
	if (self->bot.last_weapon_change_time > level.framenum)
		return true;
	self->bot.last_weapon_change_time = level.framenum + 6 * HZ;
	//Com_Printf("%s %s [%d]\n", __func__, self->client->pers.netname, level.framenum);

	// Don't change if weaapon is busy
	if (self->client->weaponstate == WEAPON_DROPPING || self->client->weaponstate == WEAPON_BUSY)
		return true;


	// If not firing weapon
	if (self->client->weaponstate == WEAPON_READY && self->client->weapon != FindItemByNum(HC_NUM) && self->client->weapon != FindItemByNum(M3_NUM))
	{
		// Random chance to pull out grenades
		if ((rand() % 2) == 0 && self->client->weapon != FindItemByNum(GRENADE_NUM) && BOTLIB_ChangeSpecialWeapon(self, GRENADE_NUM))
		{
			self->client->pers.grenade_mode = 2;
			return true;
		}

		// Random chance to just use knives
		//if ((rand() % 20) == 0 && (INV_AMMO(self, KNIFE_NUM) >= 2) && self->client->weapon != FindItemByNum(KNIFE_NUM) && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
		if (self->enemy && self->bot.enemy_dist <= 512) // More included to use knives when enemy is closer
		{
			if ((rand() % 2) == 0 && self->client->weapon != FindItemByNum(KNIFE_NUM) && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
			{
				self->client->pers.knife_mode = 1; // Throwing knives
				return true;
			}
		}
		else // Less included to use knives when enemy is far
		{
			if ((rand() % 5) == 0 && self->client->weapon != FindItemByNum(KNIFE_NUM) && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
			{
				self->client->pers.knife_mode = 1; // Throwing knives
				return true;
			}
		}
	}


	if (self->enemy && self->bot.enemy_dist <= 1200)
	{
		// Let bots use the grenades if already using
		if (self->client->weapon == FindItemByNum(GRENADE_NUM) && BOTLIB_CheckWeaponLoadedAmmo(self, GRENADE_NUM))
		{
			if (self->bot.enemy_dist > 800)
				self->client->pers.grenade_mode = 2;
			else if (self->bot.enemy_dist > 400)
				self->client->pers.grenade_mode = 1;
			else
				self->client->pers.grenade_mode = 0;
			return true;
		}
		// Let bots use the knives if already using
		if (self->client->weapon == FindItemByNum(KNIFE_NUM) && BOTLIB_CheckWeaponLoadedAmmo(self, KNIFE_NUM))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}

		// Let bots use the pistol if already using
		if (self->client->weapon == FindItemByNum(MK23_NUM) && self->client->mk23_rds == self->client->mk23_max)
		{
			return true;
		}
	}

	/*
	// Friendly fire after round should be fought with honor.
	if( team_round_countdown && ff_afterround->value )
	{
		if( ACEIT_ChangeWeapon(self,FindItem(KNIFE_NAME)) )
			return true;
		if( ACEIT_ChangeHCSpecialWeapon(self,FindItem(HC_NAME)) )
			return true;
		if( ACEIT_ChangeWeapon(self,FindItem(GRENADE_NAME)) )
		{
			self->client->pers.grenade_mode = (	self->bot.enemy_dist > 500) ? 1 : 0;
			return true;
		}
	}
	*/

	/*
	if (self->client->weapon == FindItemByNum(GRENADE_NUM))
	{
		if (self->client->weaponstate == WEAPON_ACTIVATING || self->client->weaponstate == WEAPON_FIRING)
			return true;
	}
	*/

	// Force bots use grenades only
	/*
	if (ACEIT_ChangeWeapon(self, FindItemByNum(GRENADE_NUM)))
	{
		self->client->pers.grenade_mode = 2;
		return true;
	}
	*/

	if (self->enemy == NULL)
	{
		if (BOTLIB_ChangeSpecialWeapon(self, SNIPER_NUM)) return true;

		if (INV_AMMO(self, LASER_NUM))
		{
			if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return true;
			if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
		}

		if (BOTLIB_ChangeSpecialWeapon(self, HC_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, M3_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, DUAL_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return true;

		return true;
	}
	

	// Extreme range
	if (self->bot.enemy_dist > 1300)
	{
		if (BOTLIB_ChangeSpecialWeapon(self, SNIPER_NUM)) return true;
	}

	// Long range 
	if (self->bot.enemy_dist > 1000)
	{
		/*
		// Random chance to pull out grenades
		if ((rand() % 3) == 0 && BOTLIB_ChangeSpecialWeapon(self, GRENADE_NUM))
		{
			self->client->pers.grenade_mode = 2;
			return true;
		}
		// Random chance to just use knives
		if ((rand() % 6) == 0 && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}
		*/

		if (BOTLIB_ChangeSpecialWeapon(self, SNIPER_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return true;

		// Allow bots that picked throwing knives to use them at a distance
		if (INV_AMMO(self, KNIFE_NUM) >= 2 && self->client->pers.chosenItem == FindItemByNum(KNIFE_NUM) && ACEIT_ChangeWeapon(self, FindItem(KNIFE_NAME)))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}

		if (INV_AMMO(self, SIL_NUM) && BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, DUAL_NUM)) return true;

		// If bot has a HC and healthy: 
		// keep HC equipped so the bot can try get closer to its target, instead of pulling out the pistol
		if (self->client->cannon_rds && self->client->weapon == FindItem(HC_NAME)
			&& self->client->leg_damage == 0 && self->client->bleeding == 0
			&& BOTLIB_ChangeSpecialWeapon(self, HC_NUM))
		{
			return true;
		}

		if (BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return true;
	}

	// Longer range 
	if (self->bot.enemy_dist > 700)
	{
		/*
		// Random chance to pull out grenades
		if ((rand() % 2) == 0 && BOTLIB_ChangeSpecialWeapon(self, GRENADE_NUM))
		{
			self->client->pers.grenade_mode = 2;
			return true;
		}
		// Random chance to just use knives
		if ((rand() % 3) == 0 && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}
		*/

		if (BOTLIB_ChangeSpecialWeapon(self, SNIPER_NUM)) return true;

		if (INV_AMMO(self, SIL_NUM))
		{
			if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
			if (BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return true;
		}

		if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, M3_NUM)) return true;

		// If bot has a HC and healthy: 
		// keep HC equipped so the bot can try get closer to its target, instead of pulling out the pistol
		if (self->client->cannon_rds && self->client->weapon == FindItem(HC_NAME)
			&& self->client->leg_damage == 0 && BOTLIB_ChangeSpecialWeapon(self, HC_NUM))
		{
			return true;
		}

		if ((INV_AMMO(self, KNIFE_NUM) >= 2) && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}

		if (BOTLIB_ChangeSpecialWeapon(self, DUAL_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, HC_NUM)) return true;
	}

	// Long range 
	if (self->bot.enemy_dist > 500)
	{
		/*
		// Random chance to pull out grenades
		if ((rand() % 5) == 0 && BOTLIB_ChangeSpecialWeapon(self, GRENADE_NUM))
		{
			self->client->pers.grenade_mode = 2;
			return true;
		}
		// Random chance to just use knives
		if ((rand() % 5) == 0 && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}
		*/

		if (INV_AMMO(self, LASER_NUM))
		{
			if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return true;
			if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
		}

		if (BOTLIB_ChangeSpecialWeapon(self, M3_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, SNIPER_NUM)) return true;

		// If bot has a HC and healthy: 
		// keep HC equipped so the bot can try get closer to its target, instead of pulling out the pistol
		if (self->client->cannon_rds && self->client->weapon == FindItem(HC_NAME)
			&& self->client->leg_damage == 0 && BOTLIB_ChangeSpecialWeapon(self, HC_NUM))
		{
			return true;
		}

		if ((INV_AMMO(self, KNIFE_NUM) >= 2) && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}

		if (BOTLIB_ChangeSpecialWeapon(self, DUAL_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return true;
	}

	// Medium range 
	if (self->bot.enemy_dist)
	{
		if (BOTLIB_ChangeSpecialWeapon(self, HC_NUM)) return true;

		/*
		// Random chance to pull out grenades
		if ((rand() % 10) == 0 && BOTLIB_ChangeSpecialWeapon(self, GRENADE_NUM))
		{
			self->client->pers.grenade_mode = 2;
			return true;
		}
		// Random chance to just use knives
		if ((rand() % 5) == 0 && BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM))
		{
			self->client->pers.knife_mode = 1; // Throwing knives
			return true;
		}
		*/

		if (BOTLIB_ChangeSpecialWeapon(self, M3_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, M4_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MP5_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, SNIPER_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, KNIFE_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, DUAL_NUM)) return true;
		if (BOTLIB_ChangeSpecialWeapon(self, MK23_NUM)) return true;

		// Should punch as a last resort?
	}

	// We have no weapon available for use.
	//if (debug_mode) gi.bprintf(PRINT_HIGH, "%s: No weapon available...\n", self->client->pers.netname);
	return false;
}

// ---- People's reload and bandage habits (bot_snreload 3, bot_bandage; tables in maintenance.md, 569 pickups 2024-2026)

// Seconds from the last hit to the bandage start and seconds without an enemy in view at that start, people's p10/25/50/75/90
static const float bd_hold_legs[5] = { 0.7f, 1.3f, 3.2f, 6.4f, 10.4f };
static const float bd_hold_other[5] = { 0.7f, 2.2f, 6.0f, 10.6f, 14.7f };
static const float bd_wait[5] = { 0.4f, 0.9f, 1.5f, 3.2f, 5.5f };

// A draw from a distribution given by its p10/25/50/75/90, linear between them (p0 and p100 at the ends, held flat)
static float HS_Quantile(const float* q, float u)
{
	static const float at[5] = { 0.10f, 0.25f, 0.50f, 0.75f, 0.90f };
	if (u <= at[0])
		return q[0] * u / at[0];
	for (int i = 1; i < 5; i++)
		if (u <= at[i])
			return q[i - 1] + (q[i] - q[i - 1]) * (u - at[i - 1]) / (at[i] - at[i - 1]);
	return q[4];
}

// Rounds left when people start a rifle reload: 0 33%, 1 22%, 2 17%, 3 14%, 4 or more 14%. Drawn after each reload as the most a
// top-up may leave, so the reloads land on people's mix
static int HS_ReloadMax(void)
{
	static const float cum[4] = { 0.33f, 0.55f, 0.72f, 0.86f };
	const float u = random();
	for (int k = 0; k < 4; k++)
		if (u < cum[k])
			return k;
	return 4;
}

static qboolean HS_RifleCarrier(edict_t* self)
{
	return self->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM) && INV_AMMO(self, SNIPER_NUM) > 0;
}

// Every think: this life's hits and rifle shots. Health going up means a new life (or a medkit): start over.
void BOTLIB_HumanStateTick(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if ((!bot_snreload || bot_snreload->value != 3) && (!bot_bandage || !bot_bandage->value))
		return;
	if (!self->client || !IS_ALIVE(self))
		return;
	if (self->health > a->hs_hp)
	{
		a->hs_hit_frame = a->hs_shot_frame = 0;
		a->hs_shot = false;
		a->hs_rl_max = HS_ReloadMax();
		a->hs_rds = self->client->sniper_rds;
	}
	if (self->health <= a->hs_hp - 3)
	{
		// a hit (bleeding ticks are 1-2 hp): the coming bandage waits afresh, as people's does from the last hit
		const qboolean legs = self->client->leg_damage != 0;
		a->hs_hit_frame = level.framenum;
		a->hs_bd_hold = HS_Quantile(legs ? bd_hold_legs : bd_hold_other, random());
		a->hs_bd_wait = HS_Quantile(bd_wait, random());
		if (((int)bot_bandage->value & 2) && legs && HS_RifleCarrier(self))
		{
			a->hs_bd_hold = 0.f;
			a->hs_bd_wait = HS_Quantile(bd_wait, 0.5f * random());
		}
	}
	a->hs_hp = self->health;
	if (self->client->sniper_rds < a->hs_rds)
	{
		a->hs_shot = true;
		a->hs_shot_frame = level.framenum;
	}
	if (self->client->weaponstate == WEAPON_RELOADING && self->client->weapon == FindItemByNum(SNIPER_NUM))
	{
		if (a->hs_shot)
			a->hs_rl_max = HS_ReloadMax();
		a->hs_shot = false;
	}
	a->hs_rds = self->client->sniper_rds;
}

// The last enemy has a line to the bot's eyes (within 1500 u, seen in the last 8 s)
static qboolean HS_Exposed(edict_t* self, float unseen)
{
	edict_t* ce = self->bot.aim.contact_enemy;
	if (!ce || !ce->inuse || !ce->client || ce->health <= 0 || unseen >= 8.0f)
		return false;
	vec3_t me, he;
	VectorCopy(self->s.origin, me);
	me[2] += self->viewheight;
	VectorCopy(ce->s.origin, he);
	he[2] += ce->viewheight;
	return VectorDistance(me, he) < 1500.f && gi.trace(he, NULL, NULL, me, self, MASK_SHOT).fraction >= 1.0f;
}

// People bandage and top up where no enemy has a line to them (94-95%): any live enemy's eyes with a clear line to the bot's
// eyes or chest, at any range (the line-of-sight measure of maintenance.md: eye = origin + 22, chest = origin + 11)
static qboolean HS_AnyEnemyLine(edict_t* self)
{
	vec3_t eye, chest;
	VectorCopy(self->s.origin, eye);
	eye[2] += 22.f;
	VectorCopy(self->s.origin, chest);
	chest[2] += 11.f;
	for (int i = 0; i < num_players; i++)
	{
		edict_t* e = players[i];
		if (!e || e == self || !e->inuse || !e->client || e->health <= 0 || OnSameTeam(self, e))
			continue;
		vec3_t he;
		VectorCopy(e->s.origin, he);
		he[2] += 22.f;
		if (gi.trace(he, NULL, NULL, eye, self, MASK_SHOT).fraction >= 1.0f || gi.trace(he, NULL, NULL, chest, self, MASK_SHOT).fraction >= 1.0f)
			return true;
	}
	return false;
}

// bot_bandage: whether to start bandaging now (out of view: BOTLIB_Healing runs only then). People bandage out of an enemy's view
// (94%), 1.5 s (median) after the last one was in view, 3.2 s after a leg hit and 6.0 s after another hit; about to bleed out,
// without the wait but still out of every line; under 7 hp at once.
qboolean BOTLIB_HumanBandage(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	gclient_t* cl = self->client;
	if (cl->bandaging || (!cl->bleeding && !cl->leg_damage) || self->bot.see_enemies)
		return false;
	if (cl->weaponstate != WEAPON_READY && cl->weaponstate != WEAPON_END_MAG)
		return false;
	const float unseen = a->last_seen_frame ? (level.framenum - a->last_seen_frame) * FRAMETIME : 99.f;
	const int bleed_left = (cl->bleeding + cl->bleed_remain + BLEED_TIME - 1) / BLEED_TIME;
	if (self->health < 7)
		return true;
	// about to bleed out: no wait, but out of every line first, as people do (7% in an enemy's line at 15 hp or less)
	const float since_hit = a->hs_hit_frame ? (level.framenum - a->hs_hit_frame) * FRAMETIME : 99.f;
	if (self->health > bleed_left + 6 && (since_hit < a->hs_bd_hold || unseen < a->hs_bd_wait))
		return false;
	return !HS_Exposed(self, unseen) && !HS_AnyEnemyLine(self);
}

// bot_snreload 2 (#309): a fight is live or close: an enemy seen or heard in the
// last 3 s within 1000 u, or a mate within 1000 u in a fight. In cover (state 2)
// and out of the last enemy's line counts as clear.
static qboolean BOTLIB_SnFightNear(edict_t* self, float unseen, const char** why)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* ce = a->contact_enemy;
	qboolean ce_up = ce && ce->inuse && ce->client && IS_ALIVE(ce);
	*why = NULL;
	if (self->bot.see_enemies)
		*why = "enemy in sight";
	else if (ce_up && unseen < 3.0f && VectorDistance(self->s.origin, ce->s.origin) < 1000.f)
		*why = "enemy seen";
	else if (a->heard_frame && (level.framenum - a->heard_frame) * FRAMETIME < 3.0f && VectorDistance(self->s.origin, a->heard_pos) < 1000.f)
		*why = "enemy heard";
	else
	{
		for (int i = 1; i <= game.maxclients && !*why; i++)
		{
			edict_t* m = g_edicts + i;
			if (m == self || !m->inuse || !m->client || !IS_ALIVE(m) || !OnSameTeam(self, m))
				continue;
			if (VectorDistance(self->s.origin, m->s.origin) >= 1000.f)
				continue;
			if (m->is_bot ? (m->bot.see_enemies || (m->bot.aim.engaged && (level.framenum - m->bot.aim.last_seen_frame) * FRAMETIME < 1.5f))
				: m->client->weaponstate == WEAPON_FIRING)
				*why = "mate fighting";
		}
	}
	if (!*why || self->bot.see_enemies || BOTLIB_AIM_CoverState(self) != 2)
		return *why != NULL;
	if (!ce_up)
		return false;
	vec3_t me, he;
	VectorCopy(self->s.origin, me);
	me[2] += self->viewheight;
	VectorCopy(ce->s.origin, he);
	he[2] += ce->viewheight;
	return gi.trace(he, NULL, NULL, me, self, MASK_SHOT).fraction >= 1.0f;
}

// Reload discipline (bot_aim): humans empty the magazine and only top up when
// nothing is going on. The old thresholds reloaded the SSG after every shot.
static qboolean BOTLIB_ReloadAllowed(edict_t* self)
{
	if (!bot_aim->value)
		return true;
	if (BOTLIB_EmptyAway(self))
		return BOTLIB_DLogReloadNo(self, "other-gun");	// bot_empty: his answer is another weapon
	if (BOTLIB_WeapReloadNow(self) && (self->client->weaponstate == WEAPON_END_MAG ||
		BOTLIB_CheckWeaponLoadedAmmo(self, self->client->weapon->typeNum) == 0))
		return true;	// bot_weap 1: this empty spell's drawn answer is the reload, now
	int rounds = -1, max = -1;
	gitem_t *w = self->client->weapon;
	if (!w) return true;
	if (w == FindItem(MK23_NAME))       { rounds = self->client->mk23_rds;   max = self->client->mk23_max; }
	else if (w == FindItem(DUAL_NAME))  { rounds = self->client->dual_rds;   max = self->client->dual_max; }
	else if (w == FindItem(MP5_NAME))   { rounds = self->client->mp5_rds;    max = self->client->mp5_max; }
	else if (w == FindItem(M4_NAME))    { rounds = self->client->m4_rds;     max = self->client->m4_max; }
	else if (w == FindItem(SNIPER_NAME)){ rounds = self->client->sniper_rds; max = self->client->sniper_max; }
	else if (w == FindItem(M3_NAME))    { rounds = self->client->shot_rds;   max = self->client->shot_max; }
	else if (w == FindItem(HC_NAME))    { rounds = self->client->cannon_rds; max = 2; }
	if (rounds < 0)
		return true; // not a magazine weapon we manage
	qboolean allow;
	bot_aim_state_t* a = &self->bot.aim;
	float unseen = (level.framenum - a->last_seen_frame) * FRAMETIME;
	if (w == FindItem(SNIPER_NAME))
	{
		// The rifle is never reloaded in a fight (the pistol takes close work,
		// BOTLIB_ChooseWeaponPrimary); only down to 2 rounds, out of sight and
		// out of the line of the last enemy, else cover first
		a->empty_frame = 0;
		// bot_snreload 3: people top up with the rounds left of HS_ReloadMax, a second or more after the last shot and the last
		// enemy in view (p25 1.3 s each), never in view (5%), hardly leg-damaged (2%) or bleeding (9%), and seldom twice without
		// a shot (3%)
		if (bot_snreload->value == 3 && rounds > 0 && self->client->weaponstate != WEAPON_END_MAG)
		{
			if (rounds > a->hs_rl_max || !a->hs_shot || self->client->leg_damage || self->client->bleeding || unseen < 1.0f)
				return BOTLIB_DLogReloadNo(self, "rifle-rule");
			const float since_shot = a->hs_shot_frame ? (level.framenum - a->hs_shot_frame) * FRAMETIME : 99.f;
			if (since_shot < 1.0f || self->bot.see_enemies || HS_Exposed(self, unseen) || HS_AnyEnemyLine(self))
				return BOTLIB_DLogReloadNo(self, "not-quiet");
			return true;
		}
		const int hb_lim = BOTLIB_HabSnLimit(self, rounds, max);	// bot_hab 4: the player's own top-up limit for this magazine
		if (rounds > (hb_lim >= 0 ? hb_lim : 2) && self->client->weaponstate != WEAPON_END_MAG)
			return BOTLIB_DLogReloadNo(self, "enough");
		// bot_snreload 1 (playtest #309): no top-ups at 2 rounds: empty only, or
		// the last round after a long quiet spell (nobody seen or heard for 8 s)
		if (bot_snreload->value == 2 && rounds > 0 && self->client->weaponstate != WEAPON_END_MAG)
		{
			const char* why;
			if (BOTLIB_SnFightNear(self, unseen, &why))
			{
				if (bot_debug->value > 1 && a->reload_log_frame + (int)(3 * HZ) < level.framenum)
				{
					a->reload_log_frame = level.framenum;
					gi.dprintf("%s RELOAD-HOLD Sniper Rifle (%d rounds, %s)\n", self->client->pers.netname, rounds, why);
				}
				return BOTLIB_DLogReloadNo(self, why);
			}
		}
		else if (bot_snreload->value == 1 && rounds > 0 && self->client->weaponstate != WEAPON_END_MAG)
		{
			float unheard = a->heard_frame ? (level.framenum - a->heard_frame) * FRAMETIME : 99.f;
			if (rounds > 1 || self->bot.see_enemies || unseen < 8.0f || unheard < 8.0f)
				return BOTLIB_DLogReloadNo(self, "not-quiet");
		}
		edict_t* ce = a->contact_enemy;
		qboolean seen_now = self->bot.see_enemies || unseen < 1.5f;
		qboolean exposed = false;
		if (!seen_now && ce && ce->inuse && ce->health > 0 && unseen < 8.0f)
		{
			vec3_t me, he;
			VectorCopy(self->s.origin, me);
			me[2] += self->viewheight;
			VectorCopy(ce->s.origin, he);
			he[2] += ce->viewheight;
			exposed = gi.trace(he, NULL, NULL, me, self, MASK_SHOT).fraction >= 1.0f && VectorDistance(me, he) < 1500.f;
		}
		allow = !seen_now && !exposed;
		if (!allow)
		{
			a->rl_cover_want = level.framenum + HZ;
			BOTLIB_DLogReloadNo(self, seen_now ? "enemy-seen" : "in-his-line");
		}
	}
	else if (self->client->weaponstate == WEAPON_END_MAG || rounds == 0)
	{
		// Empty under fire: break the line first (cover, or a second of strafing),
		// unless he is far, reloading himself or out of sight
		edict_t* pe = a->percept_enemy;
		qboolean exposed = (a->engaged && self->bot.see_enemies && unseen < 1.0f && self->bot.enemy_dist < 700.f &&
			pe && pe->inuse && pe->client && pe->client->weaponstate != WEAPON_RELOADING);
		if (!exposed)
		{
			a->empty_frame = 0;
			allow = true;
		}
		else
		{
			if (!a->empty_frame) a->empty_frame = level.framenum;
			float wait = BOTLIB_AIM_CoverState(self) ? 2.5f : 1.0f;
			allow = BOTLIB_AIM_CoverState(self) == 2 || (level.framenum - a->empty_frame) * FRAMETIME > wait;
			if (!allow)
				BOTLIB_DLogReloadNo(self, "cover-first");
		}
	}
	else
	{
		a->empty_frame = 0;
		qboolean spray = (w == FindItem(M4_NAME) || w == FindItem(MP5_NAME));
		qboolean quiet = !a->engaged || unseen > 2.0f;
		// Post-fight top-up for the spray guns: nobody in sight for ~1.2 s (at once
		// in cover), not worth saving the last few rounds
		if (spray)
			quiet = !self->bot.see_enemies && (unseen > 2.0f || (unseen > 1.2f && BOTLIB_AIM_CoverState(self) == 2) || !a->engaged ||
				(unseen > 1.2f && (level.framenum - a->last_hit_frame) * FRAMETIME > 1.5f));
		// bot_pers 16: the quiet top-up's limit scaled by the player's own rounds left at a top-up against their band's
		const float ps_sh = spray && BOTLIB_PersBits() ? BOTLIB_PersTopUpShare(self, w == FindItem(M4_NAME) ? 0 : 1, 0.3f) : -1.f;
		DLOG(BOTLIB_DLogRule(self, "reload", "quiet", quiet);
			BOTLIB_DLogRule(self, "reload", "calm", unseen);
			BOTLIB_DLogRule(self, "reload", "under", spray ? (int)(max * (ps_sh > 0.f ? ps_sh : 0.3f)) : w == FindItem(M3_NAME) || w == FindItem(HC_NAME) ? max : max * 0.5f));
		if (!quiet) allow = false;
		else if (spray) allow = rounds < (int)(max * (ps_sh > 0.f ? ps_sh : 0.3f));
		else if (w == FindItem(M3_NAME) || w == FindItem(HC_NAME)) allow = rounds < max;
		else allow = rounds < max * 0.5f;
		if (!allow)
			BOTLIB_DLogReloadNo(self, quiet ? "enough" : "in-a-fight");
	}
	if (allow && bot_debug->value > 1 && self->bot.aim.reload_log_frame + (int)(3 * HZ) < level.framenum)
	{
		self->bot.aim.reload_log_frame = level.framenum;
		gi.dprintf("%s RELOAD-OK %s (%d/%d rounds)\n", self->client->pers.netname, w->pickup_name, rounds, max);
	}
	if (allow && self->client->weaponstate == WEAPON_END_MAG)
		rounds = 0;
	return allow && (!BOTLIB_CoverReloadHold(self, rounds) || BOTLIB_DLogReloadNo(self, "cover-first"));
}

void BOTLIB_Reload(edict_t* self)
{
	if (BOTLIB_NadeHands(self))
		return;
	int	ammo_index, rounds = 0;
	gitem_t* ammo_item;
	qboolean loaded = true;
	qboolean clips = true;
	qboolean using_special = false; // If bot is using high powered weapon
	qboolean sn2 = bot_snreload->value >= 2 && self->client->weapon == FindItem(SNIPER_NAME);
	// bot_clone_x 8: an M4 reload by the player's own rounds left for the context (in view, the lull after a loss); the cover
	// hold still applies. -1 leaves the reload to the rules below
	if (bot_aim->value && (BOTLIB_CloneXBits() & 8) && self->client->weapon == FindItem(M4_NAME))
	{
		const int xr = BOTLIB_CloneXReload(self, self->client->m4_rds, self->client->m4_max);
		if (xr == 1 && self->client->reload_attempts == 0 && self->bot.aim.oa_state != 4 && self->bot.aim.oa_state != 3 &&
			self->client->inventory[ITEM_INDEX(FindItem(self->client->weapon->ammo))] > 0 && !BOTLIB_CoverReloadHold(self, self->client->m4_rds))
		{
			self->client->reload_attempts += 2;
			self->bot.last_weapon_reload_time = level.framenum + 2 * HZ;
			if (bot_debug->value && bot_aim->value)
				gi.dprintf("%s RELOAD-X M4 %d rounds, last enemy %.1fs ago%s\n", self->client->pers.netname, self->client->m4_rds,
					(level.framenum - self->bot.aim.last_seen_frame) * FRAMETIME, self->bot.see_enemies ? ", enemy in sight" : "");
			return;
		}
	}
	if (!BOTLIB_ReloadAllowed(self))
	{
		// bot_snreload 2: a request queued earlier must not start a top-up now
		if (sn2 && self->client->weaponstate != WEAPON_RELOADING && self->client->sniper_rds > 0)
			self->client->reload_attempts = 0;
		return;
	}
	// bot_snreload 2: one request per reload. Re-queuing every 2 s while the rifle was
	// already reloading chained extra rounds and left a stale queue that later started
	// a reload the gate above had not allowed (#309)
	if (sn2 && (self->client->weaponstate == WEAPON_RELOADING || self->client->reload_attempts > 0))
		return;
	if (bot_aim->value && (self->bot.aim.oa_state == 4 || self->bot.aim.oa_state == 3))
		return; // fetching a weapon / throwing knives: do not burn a mag

	// Limit how often this is called
	if (self->bot.last_weapon_reload_time > level.framenum)
		return;
	self->bot.last_weapon_reload_time = level.framenum + 2 * HZ;

	if (self->client->weapon == FindItem(MK23_NAME) || self->client->weapon == FindItem(DUAL_NAME)
		|| self->client->weapon == FindItem(MP5_NAME) || self->client->weapon == FindItem(M4_NAME)
		|| self->client->weapon == FindItem(M3_NAME) || self->client->weapon == FindItem(HC_NAME)
		|| self->client->weapon == FindItem(SNIPER_NAME))
	{
		// Do we have spare ammo
		if (self->client->weapon->ammo)
		{
			ammo_item = FindItem(self->client->weapon->ammo);
			ammo_index = ITEM_INDEX(ammo_item);
			if (self->client->inventory[ammo_index] < 1)
				clips = false;
			else
				clips = true;
		}

		// Check ammo
		if (self->client->weapon == FindItem(MK23_NAME))
		{
			rounds = self->client->mk23_rds;
			if (self->client->weaponstate == WEAPON_END_MAG)
				rounds = 0;
			if (rounds < 5)
				loaded = false;
			if (self->bot.see_enemies && rounds) // Don't reload until empty if facing enemy
				loaded = true;
		}
		else if (self->client->weapon == FindItem(DUAL_NAME))
		{
			rounds = self->client->dual_rds;
			if (self->client->weaponstate == WEAPON_END_MAG)
				rounds = 0;
			if (rounds < 6)
				loaded = false;
			if (self->bot.see_enemies && rounds) // Don't reload until empty if facing enemy
				loaded = true;
		}
		else if (self->client->weapon == FindItem(MP5_NAME))
		{
			using_special = true;
			rounds = self->client->mp5_rds;
			if (rounds < (bot_aim->value ? (int)(self->client->mp5_max * 0.3f) : 5))
				loaded = false;
			if (self->bot.see_enemies && rounds) // Don't reload until empty if facing enemy
				loaded = true;
		}
		else if (self->client->weapon == FindItem(M4_NAME))
		{
			using_special = true;
			rounds = self->client->m4_rds;
			if (rounds < (bot_aim->value ? (int)(self->client->m4_max * 0.3f) : 5))
				loaded = false;
			if (self->bot.see_enemies && rounds) // Don't reload until empty if facing enemy
				loaded = true;
		}
		else if (self->client->weapon == FindItem(M3_NAME))
		{
			//using_special = true;
			rounds = self->client->shot_rds;
			if (rounds < self->client->shot_max)
				loaded = false;
			if (self->bot.see_enemies && rounds) // Don't reload until empty if facing enemy
				loaded = true;
		}
		else if (self->client->weapon == FindItem(HC_NAME))
		{
			//using_special = true;
			rounds = self->client->cannon_rds;
			if (hc_single->value && self->client->pers.hc_mode) // Single barrel fire mode
			{
				if (rounds < 1)
					loaded = false;
			}
			else if (rounds < 2) // Double barrel fire mode
				loaded = false;
		}
		else if (self->client->weapon == FindItem(SNIPER_NAME))
		{
			using_special = true;
			rounds = self->client->sniper_rds;
			if (rounds < (bot_aim->value ? (bot_snreload->value == 1 ? 2 : bot_snreload->value == 3 || (BOTLIB_HabBits() & 4) ? 5 : 3) : self->client->sniper_max))
				loaded = false;
			if (self->bot.see_enemies && rounds) // Don't reload until empty if facing enemy
				loaded = true;
		}

		//Com_Printf("%s %s inv_ammo[%d] rnds[%d] loaded[%d] clips[%d]\n", __func__, self->client->pers.netname, self->client->inventory[ammo_index], rounds, loaded, clips);

		// No ammo - drop weapon
		if (!loaded && !clips)
		{
			// bot_empty 1: nobody throws a rifle away that still has rounds in it
			if (!(BOTLIB_EmptyBits(self) & 1) || rounds <= 0)
				DropSpecialWeapon(self);
		}
		// Reload
		else if (!loaded)
		{
			// If using high powered weapon that is out of ammo and bot has a full pistol, switch to pistol
			if (!bot_aim->value && rounds == 0 && using_special && self->bot.enemy_dist < 512 && self->client->mk23_rds == self->client->mk23_max)// && self->bot.see_enemies)
			{
				// Try switch to pistol instead of reloading current weapon
				BOTLIB_ChangeSpecialWeapon(self, MK23_NUM);
				return;
			}

			if (bot_debug->value > 1)
				gi.dprintf("%s RELOAD-STATE ws %d queued %d band %d/%d fov %d\n", self->client->pers.netname, self->client->weaponstate,
					self->client->reload_attempts, self->client->bandaging, self->client->bandage_stopped, self->client->desired_fov);
			self->client->reload_attempts += 2; // Reload twice in one attempt
			if (bot_debug->value && bot_aim->value)
				gi.dprintf("%s RELOAD %s %d rounds, last enemy %.1fs ago%s%s\n", self->client->pers.netname, self->client->weapon->pickup_name, rounds,
					(level.framenum - self->bot.aim.last_seen_frame) * FRAMETIME, self->bot.see_enemies ? ", enemy in sight" : "",
					BOTLIB_AIM_CoverState(self) == 2 ? ", in cover" : "");

			//Cmd_New_Reload_f(self);
		}
	}
}

// bot_dryfire, on the bot's final command: the fire decisions never look at the rounds in the gun, so an empty
// magazine weapon is fired at an enemy while the reload gate holds the reload (rifle: none with an enemy seen in
// 1.5 s or in the last one's line). Bit 1 drops the trigger on an empty gun with mags left and, out of a fight,
// queues the reload at once; bit 2 (or bot_debug) logs a DRYFIRE line at the start of each empty pull.
void BOTLIB_DryFire(edict_t* self, usercmd_t* ucmd)
{
	static int band_frame[MAX_CLIENTS];
	static qboolean pulling[MAX_CLIENTS];
	gclient_t* cl = self->client;
	int ci = (int)(self - g_edicts) - 1;
	const int mode = (int)bot_dryfire->value;
	if (!cl || ci < 0 || ci >= MAX_CLIENTS)
		return;
	if (cl->bandaging || cl->bandage_stopped)
		band_frame[ci] = level.framenum;
	gitem_t* w = cl->weapon;
	int num = w ? w->typeNum : 0;
	qboolean mag = num == MK23_NUM || num == DUAL_NUM || num == MP5_NUM || num == M4_NUM || num == M3_NUM || num == HC_NUM || num == SNIPER_NUM;
	if (!mag || self->deadflag != DEAD_NO || lights_camera_action || BOTLIB_CheckWeaponLoadedAmmo(self, num) > 0 ||
		(cl->weaponstate != WEAPON_READY && cl->weaponstate != WEAPON_END_MAG))
	{
		pulling[ci] = false;
		TELE_Weapon(self, (ucmd->buttons & BUTTON_ATTACK) != 0, 0);
		return;
	}
	int reserve = w->ammo ? cl->inventory[ITEM_INDEX(FindItem(w->ammo))] : 0;
	if (num == HC_NUM && !(hc_single->value && cl->pers.hc_mode) && reserve < 2)
		reserve = 0; // both barrels or nothing: Cmd_Reload_f refuses a single shell
	bot_aim_state_t* a = &self->bot.aim;
	float unseen = (level.framenum - a->last_seen_frame) * FRAMETIME;
	qboolean fight = self->bot.see_enemies || unseen < 1.5f;
	qboolean pull = (ucmd->buttons & BUTTON_ATTACK) != 0;
	qboolean held = (mode & 1) && pull && reserve > 0;
	if (held)
		ucmd->buttons &= ~BUTTON_ATTACK;
	TELE_Weapon(self, pull, held);
	if (pull && !pulling[ci] && ((mode & 2) || bot_debug->value))
		gi.dprintf("%s DRYFIRE %s res %d ws %d seen %d unseen %.1f dist %.0f oa %d rq %d lim %.1f cover %d band %.1f %s\n",
			cl->pers.netname, w->pickup_name, reserve, cl->weaponstate, self->bot.see_enemies, unseen > 99.f ? 99.f : unseen,
			self->enemy ? self->bot.enemy_dist : -1.f, a->oa_state, cl->reload_attempts,
			(self->bot.last_weapon_reload_time - level.framenum) * FRAMETIME, a->rl_cover_want > level.framenum,
			band_frame[ci] ? (level.framenum - band_frame[ci]) * FRAMETIME : 99.f, held ? "held" : "pulled");
	pulling[ci] = pull;
	// bot_bandage: a bleeding or leg-hit bot bandages first; a reload started now would hold the bandage back
	if ((mode & 1) && !fight && reserve > 0 && cl->reload_attempts <= 0 && !cl->bandaging && !cl->bandage_stopped &&
		!(bot_bandage->value && (cl->bleeding || cl->leg_damage)) &&
		a->oa_state != BOTLIB_OA_PICKUP && a->oa_state != BOTLIB_OA_KNIFE && !BOTLIB_CoverReloadHold(self, 0))
	{
		cl->reload_attempts += 2;
		self->bot.last_weapon_reload_time = level.framenum + 2 * HZ;
		if ((mode & 2) || bot_debug->value)
			gi.dprintf("%s DRYFIRE-RELOAD %s res %d unseen %.1f band %.1f\n", cl->pers.netname, w->pickup_name, reserve,
				unseen > 99.f ? 99.f : unseen, band_frame[ci] ? (level.framenum - band_frame[ci]) * FRAMETIME : 99.f);
	}
}

// If have sniper and not zoomed in, zoom in and return true.
// Returns false otherwise
qboolean BOTLIB_SniperZoom(edict_t* self)
{
	if (practice_on && PRACTICE_NoScope(self))
		return true;
	if (self->bot.last_sniper_zoom_time > level.framenum)
	{
		return true;
	}
	// bot_acquire 1: no scoping in on a new enemy before the bot has recognised him
	if (((int)bot_acquire->value & 1) && self->bot.aim.engaged && level.framenum < self->bot.aim.react_done_frame)
		return true;

	if (self->client->weapon == FindItem(SNIPER_NAME) && BOTLIB_HabZoomed(self))
		return !((bot_zoomfire_b->value >= 0.f && self->client->resp.team == TEAM2 ? bot_zoomfire_b : bot_zoomfire)->value && self->client->resp.sniper_mode == SNIPER_4X);	// bot_hab 8: a deep zoom is kept as it is; bot_zoomfire: and may shoot
	if (self->client->weapon == FindItem(SNIPER_NAME) && (self->client->resp.sniper_mode != SNIPER_2X || self->client->desired_fov != SNIPER_FOV2))
	{
		if (self->client->weaponstate != WEAPON_FIRING && self->client->weaponstate != WEAPON_BUSY && self->client->weaponstate != WEAPON_RELOADING
			&& !self->client->bandaging && !self->client->bandage_stopped)
		{
			//Com_Printf("%s %s sniper zoom X2 [%d]\n", __func__, self->client->pers.netname, level.framenum);
			self->bot.last_sniper_zoom_time = level.framenum + 1 * HZ;
			_SetSniper(self, BOTLIB_HabZoomLevel(self));
			return true;
		}
	}

	return false;
}

//rekkie -- collecting weapons, items, ammo -- s

// Checks if the item is on the map and can be picked up by the bot
// Instances where it cannot be picked up: it's been taken by another player, or it's just not on the map
qboolean BOTLIB_CanTouchItem(edict_t* self, int typeNum)
{
	int base = 1 + game.maxclients + BODY_QUEUE_SIZE;
	edict_t* ent = g_edicts + base;

	for (int i = base; i < globals.num_edicts; i++, ent++)
	{
		if (ent->inuse == false) continue;
		if (!ent->classname) continue;
		if (ent->solid == SOLID_NOT) continue;
		//Com_Printf("%s %s typeNum[%d] dist[%f]\n", __func__, ent->classname, ent->typeNum, VectorDistance(self->s.origin, ent->s.origin));
		if (ent->typeNum == typeNum)
			return true;
	}

	return false;
}

// Do we need a primary weapon?
// Pass parameters: primary_weapon and secondary_weapon to get a return on the weapons the bot is carrying
// The secondary_weapon only returns if the bot is using a bandolier
qboolean BOTLIB_Need_Weapons(edict_t* self, int* primary_weapon, int* secondary_weapon)
{
	int weapon_count = 0;
	qboolean band = INV_AMMO(self, BAND_NUM) ? 1 : 0;

	// Figure out what weapons we have
	for (int i = 0; i < game.num_items; i++)
	{
		if (self->client->inventory[i] > 0)
		{
			switch (itemlist[i].typeNum)
			{
			case MP5_NUM:
				if (*primary_weapon == 0)
					*primary_weapon = MP5_NUM;
				else
					*secondary_weapon = MP5_NUM;
				weapon_count++;
				break;

			case M4_NUM:
				if (*primary_weapon == 0)
					*primary_weapon = M4_NUM;
				else
					*secondary_weapon = M4_NUM;
				weapon_count++;
				break;

			case M3_NUM:
				if (*primary_weapon == 0)
					*primary_weapon = M3_NUM;
				else
					*secondary_weapon = M3_NUM;
				weapon_count++;
				break;

			case HC_NUM:
				if (*primary_weapon == 0)
					*primary_weapon = HC_NUM;
				else
					*secondary_weapon = HC_NUM;
				weapon_count++;
				break;

			case SNIPER_NUM:
				if (*primary_weapon == 0)
					*primary_weapon = SNIPER_NUM;
				else
					*secondary_weapon = SNIPER_NUM;
				weapon_count++;
				break;
			}

			//Com_Printf("%s inventory[%d] = %d [%s]\n", __func__, i, self->client->inventory[i], itemlist[i].classname);
		}
	}

	if (band && weapon_count < 2) // Bandolier: desire two primary weapons
		return true;
	if (weapon_count < 1) // Desire at least one primary weapon
		return true;

	return false; // Don't need a primary
}

// Do we need a grendes?
qboolean BOTLIB_Need_Grenades(edict_t* self)
{
	int grens_count = 0;
	qboolean band = INV_AMMO(self, BAND_NUM) ? 1 : 0;

	// Figure out what weapons we have
	for (int i = 0; i < game.num_items; i++)
	{
		if (self->client->inventory[i] > 0)
		{
			switch (itemlist[i].typeNum)
			{
			case GRENADE_NUM:
				grens_count = self->client->inventory[i];
				break;
			}
		}
	}

	if (band && grens_count < 4) // Bandolier: desire up to four greandes
		return true;
	if (grens_count < 1) // Desire at least one grenade
		return true;

	return false; // Don't need grenades
}

// Do we need a knives?
qboolean BOTLIB_Need_Knives(edict_t* self)
{
	int knives_count = 0;
	qboolean band = INV_AMMO(self, BAND_NUM) ? 1 : 0;

	// Figure out what weapons we have
	for (int i = 0; i < game.num_items; i++)
	{
		if (self->client->inventory[i] > 0)
		{
			switch (itemlist[i].typeNum)
			{
			case KNIFE_NUM:
				knives_count = self->client->inventory[i];
				break;
			}
		}
	}

	if (band && knives_count < 20) // Bandolier: desire up to 20 knives
		return true;
	if (knives_count < 4) // Desire at least a few knives
		return true;

	return false; // Don't need knives
}

// Do we need a dual pistols?
qboolean BOTLIB_Need_Dual_MK23(edict_t* self)
{
	// Figure out what weapons we have
	for (int i = 0; i < game.num_items; i++)
	{
		if (self->client->inventory[i] > 0)
		{
			switch (itemlist[i].typeNum)
			{
			case DUAL_NUM:
				return false; // Don't need another pistol
				break;
			}
		}
	}

	return true; // Desire a pair of mk23 pistols
}

// Do we need ammo for weapons we carry: mk23, primary, or secondary (if any)
// Pass parameters input: primary_weapon and secondary_weapon
// Returns ammo type
int BOTLIB_Need_Ammo(edict_t* self, int* primary_weapon, int* secondary_weapon)
{
	gitem_t* weapon;
	gitem_t* ammo_item;
	int ammo_index = 0;

	if (*primary_weapon == MP5_NUM || *secondary_weapon == MP5_NUM)
	{
		weapon = FindItem(MP5_NAME);
		ammo_item = FindItem(weapon->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < self->client->max_mp5mags)
		{
			// Check there's ammo for this weapon ready for pickup on the map
			if (BOTLIB_CanTouchItem(self, MP5_ANUM))
				return MP5_ANUM;
		}
	}
	if (*primary_weapon == M4_NUM || *secondary_weapon == M4_NUM)
	{
		weapon = FindItem(M4_NAME);
		ammo_item = FindItem(weapon->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < self->client->max_m4mags)
		{
			if (BOTLIB_CanTouchItem(self, M4_ANUM))
				return M4_ANUM;
		}
	}
	if (*primary_weapon == M3_NUM || *secondary_weapon == M3_NUM)
	{
		weapon = FindItem(M3_NAME);
		ammo_item = FindItem(weapon->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < self->client->max_shells)
		{
			if (BOTLIB_CanTouchItem(self, SHELL_ANUM))
				return SHELL_ANUM;
		}
	}
	if (*primary_weapon == HC_NUM || *secondary_weapon == HC_NUM)
	{
		weapon = FindItem(HC_NAME);
		ammo_item = FindItem(weapon->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < self->client->max_shells)
		{
			if (BOTLIB_CanTouchItem(self, SHELL_ANUM))
				return SHELL_ANUM;
		}
	}
	if (*primary_weapon == SNIPER_NUM || *secondary_weapon == SNIPER_NUM)
	{
		weapon = FindItem(SNIPER_NAME);
		ammo_item = FindItem(weapon->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < self->client->max_sniper_rnds)
		{
			if (BOTLIB_CanTouchItem(self, SNIPER_ANUM))
				return SNIPER_ANUM;
		}
	}

	// Dual MK23
	weapon = FindItem(DUAL_NAME);
	if (weapon)
	{
		ammo_item = FindItem(weapon->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < self->client->max_pistolmags)
			return DUAL_NUM;
	}

	// MK23
	weapon = FindItem(MK23_NAME);
	if (weapon)
	{
		ammo_item = FindItem(weapon->ammo);
		ammo_index = ITEM_INDEX(ammo_item);
		if (self->client->inventory[ammo_index] < self->client->max_pistolmags)
			return MK23_ANUM;
	}

	return 0;
}

// Do we need a primary weapon?
// Pass parameters input: primary_weapon and secondary_weapon
// Returns a special best fit for the weapons used
int BOTLIB_Need_Special(edict_t* self, int* primary_weapon, int* secondary_weapon)
{
	int special = 0;
	int random = 0;

	// Figure out what special items we have
	for (int i = 0; i < game.num_items; i++)
	{
		if (special)
			break;

		if (self->client->inventory[i] > 0)
		{
			switch (itemlist[i].typeNum)
			{
			case SIL_NUM:
				special = SIL_NUM;
				break;
			case SLIP_NUM:
				special = SLIP_NUM;
				break;
			case BAND_NUM:
				special = BAND_NUM;
				break;
			case KEV_NUM:
				special = KEV_NUM;
				break;
			case LASER_NUM:
				special = LASER_NUM;
				break;
			case HELM_NUM:
				special = HELM_NUM;
				break;
			}
		}
	}

	// No special items, so lets pick one based on our weapons in inventory
	if (special == 0)
	{
		if (*primary_weapon == MP5_NUM || *secondary_weapon == MP5_NUM)
		{
			random = rand() % 5;
			if (random == 0)
				return SIL_NUM;
			else if (random == 1)
				return BAND_NUM;
			else if (random == 2)
				return KEV_NUM;
			else if (random == 3)
				return LASER_NUM;
			else
				return HELM_NUM;
		}
		else if (*primary_weapon == M4_NUM || *secondary_weapon == M4_NUM)
		{
			random = rand() % 5;
			if (random == 1)
				return BAND_NUM;
			else if (random == 2)
				return KEV_NUM;
			else if (random == 3)
				return LASER_NUM;
			else
				return HELM_NUM;
		}
		else if (*primary_weapon == M3_NUM || *secondary_weapon == M3_NUM)
		{
			random = rand() % 4;
			if (random == 0)
				return SLIP_NUM;
			else if (random == 1)
				return BAND_NUM;
			else if (random == 2)
				return KEV_NUM;
			else
				return HELM_NUM;
		}
		else if (*primary_weapon == HC_NUM || *secondary_weapon == HC_NUM)
		{
			random = rand() % 4;
			if (random == 0)
				return SLIP_NUM;
			else if (random == 1)
				return BAND_NUM;
			else if (random == 2)
				return KEV_NUM;
			else
				return HELM_NUM;
		}
		else if (*primary_weapon == SNIPER_NUM || *secondary_weapon == SNIPER_NUM)
		{
			random = rand() % 4;
			if (random == 0)
				return SIL_NUM;
			else if (random == 1)
				return BAND_NUM;
			else if (random == 2)
				return KEV_NUM;
			else
				return HELM_NUM;
		}
		else // Just get a random item
		{
			random = rand() % 6;
			if (random == 0)
				return SIL_NUM;
			else if (random == 1)
				return SLIP_NUM;
			else if (random == 2)
				return BAND_NUM;
			else if (random == 3)
				return KEV_NUM;
			else if (random == 4)
				return LASER_NUM;
			else
				return HELM_NUM;
		}
	}

	return 0; // Don't need a special
}

// Locate weapons and items
int BOTLIB_LocateFloorItem(edict_t* self, int* items_to_get, int items_counter)
{
	qboolean found = false;
	edict_t* items[32]; // Items we find
	int item_nodes[32]; // Keep track of the nodes near those items
	int item_count = 0; // Total items we found
	int base = 1 + game.maxclients + BODY_QUEUE_SIZE;
	edict_t* ent = g_edicts + base;

	vec3_t mins = { -16, -16, -24 };
	vec3_t maxs = { 16, 16, 32 };
	vec3_t bmins = { 0,0,0 };
	vec3_t bmaxs = { 0,0,0 };
	//qboolean outer_break = false; // Flag to break the outer loop

	//for (int i = base; i < globals.num_edicts && !outer_break; i++, ent++)
	for (int i = base; i < globals.num_edicts; i++, ent++)
	{
		if (ent->inuse == false) continue;
		if (!ent->classname) continue;

		switch (ent->typeNum) {
		case MK23_NUM:
		case MP5_NUM:
		case M4_NUM:
		case M3_NUM:
		case HC_NUM:
		case SNIPER_NUM:
		case DUAL_NUM:
		case KNIFE_NUM:
		case GRENADE_NUM:
		case SIL_NUM:
		case SLIP_NUM:
		case BAND_NUM:
		case KEV_NUM:
		case LASER_NUM:
		case HELM_NUM:
		case MK23_ANUM:
		case MP5_ANUM:
		case M4_ANUM:
		case SHELL_ANUM:
		case SNIPER_ANUM:

			// If the item is in our list
			found = false;
			for (int j = 0; j < items_counter; j++)
			{
				if (ent->typeNum == items_to_get[j])
					found = true;
			}

			// Only look at items we want
			if (found && item_count < 32)
			{
				for (int j = 0; j < numnodes; j++)
				{
					VectorAdd(ent->s.origin, mins, bmins); // Update absolute box min/max in the world
					VectorAdd(ent->s.origin, maxs, bmaxs); // Update absolute box min/max in the world

					// If ent is touching a node
					//if (BOTLIB_BoxIntersection(ent->absmin, ent->absmax, nodes[i].absmin, nodes[i].absmax))
					if (BOTLIB_BoxIntersection(bmins, bmaxs, nodes[j].absmin, nodes[j].absmax))
					{
						//trace_t tr = gi.trace(nodes[j].origin, mins, maxs, tv(ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] + 0), NULL, MASK_PLAYERSOLID);
						trace_t tr = gi.trace(nodes[j].origin, NULL, NULL, tv(ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] + 0), NULL, MASK_PLAYERSOLID);
						if (tr.fraction == 1.0 && (self->bot.state == BOT_MOVE_STATE_NAV || self->bot.state == BOT_MOVE_STATE_NONE) && BOTLIB_CanGotoNode(self, nodes[j].nodenum, false)) // Check if bot can nav to item
						{
							items[item_count] = ent;
							item_nodes[item_count] = nodes[j].nodenum;
							item_count++;
							//outer_break = true; // Set flag to break the outer loop
							break;
						}
						else
						{
							//Com_Printf("%s %s could not visit node [%d] for item %s [%f %f %f]\n", __func__, self->client->pers.netname, nodes[j].nodenum, ent->classname, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2]);
							//Com_Printf("%s %s could not visit node [%d] for item %s dist[%f]\n", __func__, self->client->pers.netname, nodes[j].nodenum, ent->classname, VectorDistance(self->s.origin, ent->s.origin));
						}
					}
				}
			}
			break;

		default:
			break;
		}
	}

	//Com_Printf("%s %s -----\n\n", __func__, self->client->pers.netname);

	// Find the closest item
	float closest = 999999;
	float dist = 0;
	int node = INVALID;
	ent = NULL;
	for (int i = 0; i < item_count; i++)
	{
		dist = VectorDistance(self->s.origin, items[i]->s.origin);
		if (dist < closest)
		{
			closest = dist;
			ent = items[i];
			node = item_nodes[i];

		}
	}
	if (node != INVALID && ent)
	{
		self->bot.get_item = ent;
		//Com_Printf("%s %s [%d] %s [%f %f %f]\n", __func__, self->client->pers.netname, nodes[node].nodenum, ent->classname, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2]);
		//Com_Printf("%s %s goal item [%s] at node [%d] dist[%f]\n", __func__, self->client->pers.netname, ent->classname, nodes[node].nodenum, VectorDistance(self->s.origin, ent->s.origin));
		return nodes[node].nodenum;
	}
	else
	{
		self->bot.get_item = NULL;
		return INVALID;
	}

	return INVALID;
}

// Does bot need weapons, items, ammo? If so find ground based items that are close.
// Returns the node of the item and sets the item for the bot to walk toward when its nearby
int BOTLIB_GetEquipment(edict_t* self)
{
	int primary_weapon = 0;
	int secondary_weapon = 0;
	//qboolean need_weapon = BOTLIB_Need_Weapons(self, &primary_weapon, &secondary_weapon);
	int ammo_type = BOTLIB_Need_Ammo(self, &primary_weapon, &secondary_weapon);
	int special = BOTLIB_Need_Special(self, &primary_weapon, &secondary_weapon);
	qboolean need_grenades = BOTLIB_Need_Grenades(self);
	qboolean need_dual_mk23 = BOTLIB_Need_Dual_MK23(self);
	//qboolean need_knives = BOTLIB_Need_Knives(self);
	//Com_Printf("%s wep[%d][%d][%d] gren[%d] knife[%d] dual[%d] ammo[%d] special[%d]\n", __func__, need_weapon, primary_weapon, secondary_weapon, need_grenades, need_knives, need_dual_mk23, ammo_type, special);

	int items_to_get[32];
	int items_counter = 0;

	// Acceptable primary weapon choices
	if (primary_weapon == 0)
	{
		items_to_get[0] = MP5_NUM;
		items_to_get[1] = M4_NUM;
		items_to_get[2] = M3_NUM;
		items_to_get[3] = HC_NUM;
		items_to_get[4] = SNIPER_NUM;
		items_counter += 5;
	}
	// Acceptable secondary weapon choices (if bandolier equipped)
	qboolean band = INV_AMMO(self, BAND_NUM) ? 1 : 0;
	if (band && primary_weapon && secondary_weapon == 0)
	{
		// Only add a weapon if not already in our inventory
		if (primary_weapon != MP5_NUM)
		{
			items_to_get[items_counter] = MP5_NUM;
			items_counter++;
		}
		if (primary_weapon != M4_NUM)
		{
			items_to_get[items_counter] = M4_NUM;
			items_counter++;
		}
		if (primary_weapon != M3_NUM)
		{
			items_to_get[items_counter] = M3_NUM;
			items_counter++;
		}
		if (primary_weapon != HC_NUM)
		{
			items_to_get[items_counter] = HC_NUM;
			items_counter++;
		}
		if (primary_weapon != SNIPER_NUM)
		{
			items_to_get[items_counter] = SNIPER_NUM;
			items_counter++;
		}
	}
	if (ammo_type)
	{
		items_to_get[items_counter] = ammo_type;
		items_counter++;

		// Because MK23 ammo can come from clips or pistols, try look for both
		if (ammo_type == MK23_ANUM)// && BOTLIB_CanTouchItem(self, DUAL_NUM))
		{
			items_to_get[items_counter] = DUAL_NUM;
			items_counter++;
		}
		if (ammo_type == DUAL_NUM)// && BOTLIB_CanTouchItem(self, MK23_ANUM))
		{
			items_to_get[items_counter] = MK23_ANUM;
			items_counter++;
		}

	}
	if (special)
	{
		items_to_get[items_counter] = special;
		items_counter++;
	}
	if (need_grenades)
	{
		items_to_get[items_counter] = GRENADE_NUM;
		items_counter++;
	}
	if (need_dual_mk23)
	{
		items_to_get[items_counter] = DUAL_NUM;
		items_counter++;
	}

	// Debug output
	if (0 && items_counter)
	{
		Com_Printf("%s items_to_get [", __func__);
		for (int i = 0; i < items_counter; i++)
		{
			gitem_t* item = GET_ITEM(items_to_get[i]);
			Com_Printf(" %s ", item->classname);
		}
		Com_Printf("]\n");
	}

	return BOTLIB_LocateFloorItem(self, items_to_get, items_counter);
}
//rekkie -- collecting weapons, items, ammo -- e
