#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"


 //== GLOBAL SEMAPHORE ==
int	antSearch;

short int** path_table;
nav_area_t nav_area;

qboolean	nodeused[MAX_PNODES]; // This is used for a FAST check if the node has been used
short int	nodefrom[MAX_PNODES]; // Stores how we got here once the node is closed
float		nodeweight[MAX_PNODES]; // The weight of the node based on distance

/* =========================================================
The basic system works by using a single linked list and accessing information from the node array

1) The current node is found
2) All links from it are propogated - if not already done by another node
3) If we haven't found the target node then we get the next open node and go to 1
4) If we have the target node we return the path to it
5) If we run out of nodes then we return INVALID

This idea is based on "Path Finding Via 'Ant Races'  (a floodfill algorithm)"
by Richard Wesson. It is easy to optimise this code to make it even more efficient.

============================================================= */


//=========================
// Init the search path variables
//=========================
void AntInitSearch(edict_t* ent)
{
	//Make sure the lists and arrays used are all set to the correct values and EMPTY!
	memset(nodeused, 0, sizeof(nodeused));
	memset(nodefrom, INVALID, sizeof(nodefrom));
	while (!SLLempty(&ent->pathList))
	{
		SLLpop_front(&ent->pathList);
	}
}

/////////////////////////////////////////////////////////
// Check if any bot is navigating to the selected node //
/////////////////////////////////////////////////////////
qboolean Botlib_Nav_NodeInUse(edict_t* self, int node)
{
	//Com_Printf("%s ===============\n", __func__);

	if (node == INVALID)
		return false;

	short int i;
	for (i = 0; i < num_players; i++)
	{
		if (players[i]->is_bot == false || players[i] == self || players[i]->solid == SOLID_NOT || ACEAI_IsEnemy(self, players[i]) == false)
			continue;

		botlib_sll_t* list = &players[i]->pathList;
		if (list == NULL || list->head == NULL) // No path, or no head
			continue;

		botlib_sll_nodes_t* sll_node = list->head;

		// Setup nodes
		int current_node = players[i]->bot.current_node;
		int next_node = sll_node->node;

		// Loop through the linked list
		while (sll_node != NULL) // If no next
		{
			// Check if we're done, also sanity check
			if (current_node == players[i]->bot.goal_node || current_node == INVALID || next_node == INVALID)
				break;

			if (next_node == node)
			{
				//if (players[i]->client)
				//	Com_Printf("%s node[%d] is in use by %s\n", __func__, node, players[i]->client->pers.netname);
				return true;
			}

			//Com_Printf("%s curr[%d] next[%d] goal[%d]\n", __func__, current_node, next_node, self->bot.goal_node);


			// Get next node
			current_node = next_node;
			if ((sll_node = sll_node->next) == NULL) // No next node
				break;
			next_node = sll_node->node;

		}
	}

	//Com_Printf("%s ===============\n\n", __func__);

	return false;
}

//=========================
// StartSearch
//=========================
//
// returns true if a path is found
// false otherwise
//
int quick = 0;
int normal = 0;
qboolean	AntStartSearch(edict_t* ent, int from, int to, qboolean path_randomization)
{
	// Safety first!
	if (from == INVALID || to == INVALID)
		return false;

	//rekkie -- Dijkstra pathing -- s
	if (1)
	{
		//clock_t clock_begin = clock();	// Start performance clock
		//if (AntQuickPath(ent, from, to))
		{
			//Com_Printf("%s AntQuickPath()\n", __func__);

			//clock_t clock_end = clock();
			//double res = (double)(clock_end - clock_begin) / CLOCKS_PER_SEC;
			//if (res == 0) quick++;
			//Com_Printf("%s execution took %f seconds. Quick %d\n", __func__, res, quick);

			//return true;
		}
		//else
		{
			if (BOTLIB_DijkstraPath(ent, from, to, path_randomization))
			//if (BOTLIB_DijkstraHeightPath(ent, from, to, path_randomization))
			//if (BOTLIB_HighestPath(ent, from, to, path_randomization))
			{
				//Com_Printf("%s BOTLIB_DijkstraPath()\n", __func__);

				//clock_t clock_end = clock();
				//double res = (double)(clock_end - clock_begin) / CLOCKS_PER_SEC;
				//if (res == 0) normal++;
				//Com_Printf("%s execution took %f seconds. Normal %d\n", __func__, res, normal);

				return true;
			}
		}

		return false;
	}
	//rekkie -- Dijkstra pathing -- e


	//@@ TESTING ONLY!! antSearch always available
	antSearch = 1;
	// Check we're allowed to search - if so, do it
	if (1)// (antSearch > 0) && (ent->antLastCallTime < level.framenum - ANT_FREQ) )
	{
		//Com_Printf("%s AntFindPath()\n", __func__);
		// Decrement the semaphore to limit calls to this function
		//@@ If we ever get multithreading then we can increment later
		antSearch--;
		// make a note of when this bot last made a path call
		ent->antLastCallTime = level.framenum;
		// Set up the lists
		AntInitSearch(ent);
		// If we found a path
		if (AntFindPath(ent, from, to))
		{
			// pathList now contains the links in reverse order
			return true;
		}
	}

	// We can use the quick node search method here to get our path and put it in the pathList
	// the same way we do with the AntSearch mode. This will have the side effect of finding
	// bad paths and removing them.
	if (AntQuickPath(ent, from, to))
	{
		//Com_Printf("%s AntQuickPath()\n", __func__);
		return true;
	}
	// If not allowed to search and no path
	AntInitSearch(ent);	// Clear out the path storage
	return false;
}

//=================================
// QuickPath
//=================================
//
// Uses the old path array to get a quick answer and removes bad paths
//

qboolean AntQuickPath(edict_t* ent, int from, int to)
{
	int	newNode = from;
	int	oldNode = 0;
	int loopProtection = 0; //rekkie -- DEV_1

	// Clean out the arrays, etc.
	AntInitSearch(ent);
	nodeused[from] = true;
	// Check we can get from->to and that the path is complete
	while (newNode != INVALID)
	{
		oldNode = newNode;
		// get next node
		newNode = path_table[newNode][to];
		if (newNode == to)
		{
			// We're there - store it then build the path
			nodeused[newNode] = true;
			nodefrom[newNode] = oldNode;
			break;
		}
		else if (newNode == INVALID)
		{
			// We have a bad path
			break;
		}
		else if (!nodeused[newNode])
		{
			// Not been here yet - store it!
			nodeused[newNode] = true;
			nodefrom[newNode] = oldNode;
		}
		else
			break; // LOOP encountered
	}

	// If successful, build the pathList
	if (newNode == to)
	{
		SLLpush_front(&ent->pathList, to);
		while (newNode != from)
		{
			//rekkie -- s
			if (newNode >= numnodes || newNode < 0)
			{
				if (debug_mode)
					gi.dprintf("%s newNode out of bounds!\n", __func__);
				return false;
			}
			//rekkie -- e

			// Push the
			SLLpush_front(&ent->pathList, nodefrom[newNode]);
			newNode = nodefrom[newNode];
		}
		return true;
	}
	// else wipe out the bad path!
	else
	{
		newNode = oldNode;
		while (newNode != from)
		{
			path_table[nodefrom[newNode]][to] = INVALID;

			//rekkie -- DEV_1 -- s
			if (loopProtection < numnodes)
				loopProtection++;
			else
			{
				if (debug_mode)
					debug_printf("%s ------------------- Bad while loop. Forcing exit.\n", __func__);
				break;
			}
			//rekkie -- DEV_1 -- e
		}
		path_table[from][to] = INVALID;
	}
	return false;
}

//rekkie -- ZigZag pathing -- s
// The bot will zig and zag from node to node, trying to avoid enemy fire
qboolean BOTLIB_ZigZagPath(edict_t* ent, int from, int to)
{
	//Com_Printf("%s [%d]\n", __func__, level.framenum);

	// Sanity check
	if (from == INVALID || to == INVALID)
		return false;

	AntInitSearch(ent); // Clear out the path storage
	for (int i = 0; i < numnodes; i++)
		nodeweight[i] = NAV_INFINITE;

	int	newNode = INVALID; // Stores the node being tested
	int atNode = from; // Current node we're visiting
	botlib_sll_t openList; // Locally declared OPEN list
	openList.head = openList.tail = NULL; // Init the list

	float weight; // Weight of the node we're visiting
	nodeweight[atNode] = 0; // Set the weight to 0 (distance from self to self is 0)
	nodefrom[atNode] = atNode; // Set the parent node to itself
	//nodeused[atNode] = true; // Add the starting node to the visited CLOSED list
	SLLpush_back(&openList, from); // Store it


	while (!SLLempty(&openList)) // While there are nodes on the OPEN list
	{
		atNode = SLLfront(&openList); // Get the next node
		if (atNode == to) // If the next node is the goal node
		{
			//Com_Printf("%s [%d] next node found a path\n", __func__, level.framenum);
			break; // We found a path
		}


		// Update node weights, but don't add them to the list
		for (int i = 0; i < nodes[atNode].num_links; i++) // Look at each link from this node
		{
			if (nodes[atNode].links[i].targetNode == INVALID)
				continue;

			newNode = nodes[atNode].links[i].targetNode; // Get the next linked node
			if (nodeused[newNode] == false) // If the node has not been visited (CLOSED LIST)
			{
				weight = nodeweight[atNode] + nodes[atNode].links[i].cost;

				if (nodeweight[newNode] == NAV_INFINITE || nodeweight[newNode] < weight)
				{
					nodeweight[newNode] = weight; // Update the weight
					nodefrom[newNode] = atNode; // Update the parent node (open list)
					SLLpush_back(&openList, newNode); // Add it to the open list
				}
			}
		}

		SLLpop_front(&openList); // Remove atNode from the OPEN List
		nodeused[atNode] = true;  // Mark node as visited (CLOSED LIST)
	}


	// Free up the memory we allocated
	SLLdelete(&openList);

	// Optimise stored path with this new information
	if (newNode == to)
	{
		// Make the path using the fromnode array pushing node numbers on in reverse order
		// so we can SLLpop_front them back later
		SLLpush_front(&ent->pathList, newNode);

		//rekkie -- DEV_1 -- s
		// This happens when a bot dies and respawns, nodefrom[to] spits out INVALID
		// Check if INVALID to avoid accessing [-1] array
		if (nodefrom[to] != INVALID)
			//rekkie -- DEV_1 -- e
			path_table[nodefrom[to]][to] = to; // Set the to path in node array because this is shortest path

		//Com_Printf("%s path_table[ nodefrom[%d][%d] = %d\n", __func__, to, to, to);
		//int prev_newNode = newNode;

		// We earlier set our start node to INVALID to set up the termination
		// Check if there is a path, and it's not the node we're standing on (safety check)
		while ((newNode = nodefrom[newNode]) != INVALID && (newNode != from))
		{
			//Com_Printf("%s %d = nodefrom[%d]\n", __func__, newNode, prev_newNode);
			//prev_newNode = newNode;

			// Push it onto the pathlist
			SLLpush_front(&ent->pathList, newNode);
			// Set the path in the node array to match this shortest path
			path_table[nodefrom[newNode]][to] = newNode;

			//Com_Printf("%s path_table[ nodefrom[%d][%d] = %d\n", __func__, newNode, to, newNode);
		}

		//Com_Printf("%s EXIT PATH\n\n", __func__);

		// Each time a path is found, make a copy
		ent->bot.node_list_count = BOTLIB_SLL_Query_All_Nodes(ent, &ent->pathList, ent->bot.node_list, MAX_NODELIST); // Retrieve the nodes in the list
		ent->bot.node_list_current = 0;
		if (ent->bot.node_list_count) // Set the current and next nodes
		{
			ent->bot.current_node = ent->bot.node_list[0];
			ent->bot.next_node = ent->bot.node_list[1];
		}

		if (0)
		{
			Com_Printf("%s [%d] s[%d] g[%d] node_list[", __func__, level.framenum, from, to);
			for (int i = 0; i < ent->bot.node_list_count; i++)
			{
				Com_Printf(" %d ", ent->bot.node_list[i]);
			}
			Com_Printf(" ]\n");
		}

		//Com_Printf("%s [%d] found a path\n", __func__, level.framenum);
		return true;
	}

	//Com_Printf("%s failed to find a path\n", __func__);
	return false;
}

//rekkie -- Dijkstra height pathing -- s
#if 0
// Function unfinished. Wanted bots to prefer taking higher paths.
qboolean BOTLIB_DijkstraHeightPath(edict_t* ent, int from, int to, qboolean path_randomization)
{
	//Com_Printf("%s from[%d] to[%d]\n", __func__, from, to);

	// Sanity check
	if (from == INVALID || to == INVALID)
		return false;

	

	AntInitSearch(ent); // Clear out the path storage
	for (int i = 0; i < numnodes; i++)
		nodeweight[i] = NAV_INFINITE;

	int	newNode = INVALID; // Stores the node being tested
	int atNode = from; // Current node we're visiting
	botlib_sll_t openList; // Locally declared OPEN list
	openList.head = openList.tail = NULL; // Init the list

	float weight; // Weight of the node we're visiting
	nodeweight[atNode] = 0; // Set the weight to 0 (distance from self to self is 0)
	nodefrom[atNode] = atNode; // Set the parent node to itself
	SLLpush_back(&openList, from); // Store it

	while (!SLLempty(&openList) && newNode != to) // While there are nodes on the OPEN list
	{
		atNode = SLLfront(&openList); // Get the next node
		if (atNode == to) // If the next node is the goal node
		{
			break; // We found a path
		}

		for (int i = 0; i < nodes[atNode].num_links; i++) // Look at each link from this node
		{
			if (nodes[atNode].links[i].targetNode == INVALID)
				continue;
			if (nodes[atNode].links[i].targetNodeType == NODE_POI_LOOKAT) // POI look at nodes are not real links
				continue;

			newNode = nodes[atNode].links[i].targetNode; // Get the next linked node
			weight = nodeweight[atNode] + nodes[atNode].links[i].cost; // Get the weight of the node we're visiting + the cost to the new node

			if (nodeused[newNode] == false) // If the node has not been visited (CLOSED LIST)
			{
				// If weight is less than the weight of the new node
				if (weight < nodeweight[newNode])
				{
					nodeweight[newNode] = weight; // Update the weight
					nodefrom[newNode] = atNode; // Update the parent node (open list)
					SLLpush_back(&openList, newNode); // Store it
				}
			}

			if (newNode == to) // If node being linked is the goal node
			{
				//Com_Printf("%s [%d] normal found a path\n", __func__, level.framenum);
				break; // We found a path
			}
		}

		SLLpop_front(&openList); // Remove atNode from the OPEN List
		nodeused[atNode] = true;  // Mark node as visited (CLOSED LIST)
	}

	// Free up the memory we allocated
	SLLdelete(&openList);

	// Optimise stored path with this new information
	if (newNode == to)
	{
		// Make the path using the fromnode array pushing node numbers on in reverse order so we can SLLpop_front them back later
		SLLpush_front(&ent->pathList, newNode);

		// We earlier set our start node to INVALID to set up the termination
		// Check if there is a path, and it's not the node we're standing on (safety check)
		while ((newNode = nodefrom[newNode]) != INVALID && (newNode != from))
		{
			SLLpush_front(&ent->pathList, newNode); // Push it onto the pathlist
		}

		// Each time a path is found, make a copy
		ent->bot.node_list_count = BOTLIB_SLL_Query_All_Nodes(ent, &ent->pathList, ent->bot.node_list, MAX_NODELIST); // Retrieve the nodes in the list
		ent->bot.node_list_current = 0;
		if (ent->bot.node_list_count) // Set the current and next nodes
		{
			ent->bot.current_node = ent->bot.node_list[0];
			ent->bot.next_node = ent->bot.node_list[1];
		}

		return true;
	}

	//Com_Printf("%s failed to find a path\n", __func__);
	return false;
}
#endif
//rekkie -- Dijkstra Height Pathing -- e

#if 0
qboolean BOTLIB_NodeCanSeeEnemyPath(edict_t* ent, int atNode)
{
	// Check if node path can be seen by enemies
	if (nodes[atNode].num_vis_nodes) // && random() <= 0.2) // && ent->bot.enemies_num && random() <= 0.2)
	{
		for (int v = 0; v < nodes[atNode].num_vis_nodes; v++) // each vis node
		{
			/*
			for (int e = 0; e < num_players; e++) // each enemy
			{
				if (OnSameTeam(ent, players[e])) continue;

				for (int nl = 0; nl < players[e]->bot.node_list_count; nl++) // each node within the enemy's path
				{
					if (players[e]->bot.node_list[nl] == nodes[atNode].vis_nodes[v]) // does our node see the enemy path?
					{
						return true;
					}
				}
			}
			*/

			/*
			for (int e = 0; e < ent->bot.enemies_num; e++) // each enemy
			{
				for (int nl = 0; nl < players[ent->bot.enemies[e]]->bot.node_list_count; nl++) // each node within the enemy's path
				{
					if (players[ent->bot.enemies[e]]->bot.node_list[nl] == nodes[atNode].vis_nodes[v]) // does our node see the enemy path?
					{
						return true;
					}
				}
			}
			*/

			if (ent->enemy)
			{
				for (int nl = 0; nl < ent->enemy->bot.node_list_count; nl++) // each node within the enemy's path
				{
					if (ent->enemy->bot.node_list[nl] == nodes[atNode].vis_nodes[v]) // does our node see the enemy path?
					{
						return true;
					}
				}
			}
		}
	}
	return false;
}
#endif


// =-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-
// Pathing is working, however some things to add,fix,do...
// 
// 2) Also need to test ALL failure points, and try to trigger failures and test if its handled correctly.
// 
// 3) Cache all nodes in each area. Leave room for an extra node (explained below what we use the extra for)
// 
// 4) Currently when BOTLIB_CanVisitNode() is called, it will search all nodes. I need this to search and path only the
//		areas which are involved in the search. Currently the next_node/edge node is located outside the current area of the bot,
//		and just inside the next area (the border). Therefore, I should include that extra node in the search. So if we're in Area 0, 
//		and the next node is in Area 1 (next to Area 0), then search will be all nodes in Area 0 + the single node from Area 1. 
//		Once the search + path is conducted, remove the node from the search.
// 
// 5) Deal with situtations where the areas are connected, but the goal node is not accessible in the last area. Perhaps after checking
//		if the areas connect, run a BOTLIB_CanVisitNode() search on the last area to see if it connects from the last edge node 
//		to the final goal node. ALSO, there might a scenario where the random selected last edge node does not connect, but one of the
//		many other edge nodes might? I guess in such a case, a connection might path through the other edge nodes anyway.
// 
// 6) When selecting a path from nav_area.dfs_paths[self->bot.path_taken][i], the paths are a series of contigous areas A>B>C>D,etc
//		I need an algorithm (similar to the heightmap) to see if areas are being overly used, and/or taking the higher area is preferred
//		over a lower area. I could also cache area combos and check agains them. Going back to the heightmap idea, if area C (middle TJ)
//		is being overly used, just check if any of the paths contain 'C' and avoid using them?
// 
// 7) When picking a random edge node, perhaps I could pick the closest edge node to the current node, thereby making it a shortest path
//		by direct line. However, this isn't the shortest 'path', only a direct line.
// 
// 8) Check if other bots are using the edge node, if so, pick another edge node if available.
// 
// 9) Move some of the arrays over to dynamic allocated memory, build the array as a single block (single malloc call)
// 
//=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-

int DFS_area_nodes[MAX_NAV_AREAS][MAX_NAV_AREAS_NODES]; // Area nodes - [(32 * 1024) * 4 bytes = 132k]
int DFS_area_edges[MAX_NAV_AREAS][MAX_NAV_AREAS_EDGES]; // Area edge nodes (area edges that connect to other areas) - [(32 * 64) * 4 bytes = 8k]

// Init data used when selecting nodes
void BOTLIB_InitAreaNodes(void)
{
	for (int a = 0; a < MAX_NAV_AREAS; a++)
	{
		for (int n = 0; n < MAX_NAV_AREAS_NODES; n++)
		{
			DFS_area_nodes[a][n] = INVALID;
		}
	}

	for (int a = 0; a < MAX_NAV_AREAS; a++)
	{
		for (int e = 0; e < MAX_NAV_AREAS_EDGES; e++)
		{
			DFS_area_edges[a][e] = INVALID;
		}
	}
}

void BOTLIB_InitAreaConnections(void)
{
	// For all areas, find all their connecting neighbors.
	for (int i = 0; i < MAX_NAV_AREAS; i++)
	{
		for (int a = 0; a < MAX_NAV_AREAS; a++)
		{
			nav_area.adjacency_matrix[i][a] = INVALID; // Adjacency matrix
		}
	}
	int targetNode = INVALID;
	int targetArea = INVALID;
	for (int i = 0; i < MAX_NAV_AREAS; i++)
	{
		for (int n = 0; n < numnodes; n++)
		{
			if (nodes[n].area == i)
			{
				for (int l = 0; l < nodes[n].num_links; l++)
				{
					targetNode = nodes[n].links[l].targetNode;
					targetArea = nodes[targetNode].area;

					//nav_area.adjacency_matrix[i][targetArea] = targetArea;
					//gi.dprintf("Node[%d] Area[%d] connects to Node[%d] Area[%d]\n", n, i, targetNode, targetArea);
					if (targetArea != INVALID && targetArea != i) {
						if (targetArea != i)
						{
							nav_area.adjacency_matrix[i][targetArea] = targetArea;
						}
					}
				}
			}
		}
	}

	BOTLIB_UpdateAllAreaEdges(); // Update edge connections

	// Find total areas
	nav_area.total_areas = 0;
	for (int i = 0; i < MAX_NAV_AREAS; i++)
	{
		for (int a = 0; a < MAX_NAV_AREAS; a++)
		{
			if (nav_area.adjacency_matrix[i][a] != INVALID)
			{
				nav_area.total_areas++;
				break;
			}
		}
	}

	if (nav_area.total_areas == 0)
	{
		Com_Printf("%s WARNING: Map has no area nodes. Bot pathing will be less optimal and large maps not supported.\n", __func__);
		return;
	}

	// Print connections
	/*
	for (int i = 0; i < MAX_NAV_AREAS; i++)
	{
		for (int a = 0; a < MAX_NAV_AREAS; a++)
		{
			if (nav_area.adjacency_matrix[i][a] != INVALID)
			{
				Com_Printf("Nav area [%d] connects to [%d]\n", i, a);
			}
		}
	}
	*/


	// Cache all the nodes in each area
	BOTLIB_MallocAreaNodes(); // Alloc memory for area nodes
	// Check if memory was allocated
	if (nav_area.area_nodes && nav_area.area_nodes[0])
	{
		// Init areas with INVALID
		for (int i = 0; i < MAX_NAV_AREAS; ++i)
		{
			for (int n = 0; n < MAX_NAV_AREAS_NODES; n++)
			{
				nav_area.area_nodes[i][n] = INVALID;
			}
		}

		// Cache all the nodes in each area -- currently a max of (MAX_NAV_AREAS_NODES - 1) nodes per area is allowed
		qboolean reached_max_area_nodes;
		//qboolean notified = false;
		for (int i = 0; i < numnodes; i++)
		{
			reached_max_area_nodes = true;
			for (int n = 0; n < (MAX_NAV_AREAS_NODES - 1); n++) // Cache up to (MAX_NAV_AREAS_NODES - 1)
			{
				if (nav_area.area_nodes[nodes[i].area][n] == INVALID)
				{
					reached_max_area_nodes = false;
					nav_area.area_nodes[nodes[i].area][n] = nodes[i].nodenum;
					break;
				}
			}
			if (reached_max_area_nodes)// && notified == false)
			{
				//notified = true;
				Com_Printf("%s Nav area [%d] reached_max_area_nodes [%d]\n", __func__, nodes[i].area, MAX_NAV_AREAS_NODES);
				break;
			}
		}

		BOTLIB_RandomizeAreaColors();

		/*
		// Print out area nodes
		int total_nodes;
		for (int i = 0; i < MAX_NAV_AREAS; ++i)
		{
			if (nav_area.area_nodes[i][0] == INVALID)
				continue;

			total_nodes = 0;

			Com_Printf("%s Area [%d] nodes: ", __func__, i);
			for (int n = 0; n < MAX_NAV_AREAS_NODES; n++)
			{
				if (nav_area.area_nodes[i][n] == INVALID)
					break;

				Com_Printf(" %d ", nav_area.area_nodes[i][n]);
				total_nodes++;
			}
			Com_Printf("\nTotal nodes: %d\n", total_nodes);
		}
		*/
	}
}

// Create area nodes mallocs
void BOTLIB_MallocAreaNodes(void)
{
	// Dynamically cache all the nodes in each area -- currently a max of 1024 nodes per area is allowed
	//area_nodes[MAX_NAV_AREAS][MAX_NAV_AREAS_NODES]; // A collection of all nodes in an area
	nav_area.area_nodes = (int**)malloc(sizeof(*nav_area.area_nodes) * MAX_NAV_AREAS);
	if (!nav_area.area_nodes) {
		Com_Printf("%s Memory allocation failed for nav_area.area_nodes\n", __func__);
		nav_area.area_nodes = NULL;
	}
	else
	{
		for (int i = 0; i < MAX_NAV_AREAS; ++i)
		{
			nav_area.area_nodes[i] = (int*)malloc(sizeof(*(nav_area.area_nodes[i])) * MAX_NAV_AREAS_NODES);
			if (!nav_area.area_nodes[i])
			{
				Com_Printf("%s Memory allocation failed for nav_area.area_nodes\n", __func__);
				//nav_area.area_nodes = NULL;
			}
		}
		// Now we can use nav_area.area_nodes[i][j] to access any element :)
	}
}
// Free area nodes mallocs
void BOTLIB_FreeAreaNodes(void)
{
	if (nav_area.area_nodes)
	{
		for (int i = 0; i < MAX_NAV_AREAS; ++i)
		{
			if (nav_area.area_nodes[i])
			{
				free(nav_area.area_nodes[i]); // Freeing memory allocated for each row separately
				nav_area.area_nodes[i] = NULL;
			}
		}
		free(nav_area.area_nodes); // And then freeing the pointer to the pointers
		nav_area.area_nodes = NULL;
	}
}

// This initiates bot travel from current node to goal node
// 1) The bot will use area nodes if map has areas (Efficient),
// 2) Alternatively it will fallback to doing node-to-node pathing (Less efficient)
// 3) path_randomization only applies to the fallback method
qboolean BOTLIB_CanGotoNode(edict_t* self, int goal_node, qboolean path_randomization)
{
	if (goal_node == INVALID)
		return false;

	self->bot.node_list_count = 0;

	// New pathing - if area nodes are supported
	if (nav_area.total_areas > 0 && goal_node)
	{
		Com_Printf("%s %s goal_node[%i]\n", __func__, self->client->pers.netname, goal_node);
		if (BOTLIB_CanVisitAreaNode(self, goal_node)) // Get area-to-area (low resolution) path
		{
			while (BOTLIB_GetNextAreaNode(self)) // Get node-to-node (full resolution) path using area-to-area path
			{
			}

			// Add the goal to the end of the node list + terminate
			if (self->bot.node_list_count && self->bot.node_list_count < MAX_NODELIST - 1)
			{
				self->bot.node_list[self->bot.node_list_count++] = self->bot.goal_node; // Save goal node
				self->bot.node_list[self->bot.node_list_count] = INVALID; // Terminate
			}

			return true; // Success
		}
		else
		{
			Com_Printf("%s %s failed #1 \n", __func__, self->client->pers.netname);
			return false; // Failure
		}
	}
	else // Fallback to old pathing
	{
		self->bot.goal_node = INVALID;
		//self->bot.goal_node = goal_node;
		qboolean canVisit = BOTLIB_CanVisitNode(self, goal_node, path_randomization, INVALID, false);

		//gi.dprintf("BOTLIB_CanVisitNode? %d\n", canVisit);
		if (canVisit)
		{
			// Add the goal to the end of the node list + terminate
			if (self->bot.node_list_count && self->bot.node_list_count < MAX_NODELIST - 1)
			{
				self->bot.node_list[self->bot.node_list_count++] = self->bot.goal_node; // Save goal node
				self->bot.node_list[self->bot.node_list_count] = INVALID; // Terminate
			}

			BOTLIB_GapWay(self, true);
			return true; // Success
		}
	}
	BOTLIB_GapWay(self, false);

	// Failed #2 is super common, it just means that the bot cannot reach the goal node within the
	// bounds of how long distances can be calculated. It's not a failure, just a limitation.
	//Com_Printf("%s %s failed #2 \n", __func__, self->client->pers.netname);
	return false; // Failure to find path
}

// Checks if goal is reachable from current node
qboolean BOTLIB_CanVisitAreaNode(edict_t* self, int goal_node)
{
	if (goal_node == INVALID)
	{
		Com_Printf("%s INVALID PATH: goal_node is invalid\n", __func__);
		return false;
	}

	// Com_Printf("\n\n========================================================\n", __func__);
	// Com_Printf("%s Heading for goal node[%d] area[%d]\n", __func__, goal_node, self->bot.goal_area);
	// Com_Printf("========================================================\n", __func__);

	//BOTLIB_InitAreaConnections();

	// Init area
	self->bot.start_area = INVALID;
	//self->bot.current_area = INVALID;
	//self->bot.goal_area = INVALID;

	self->bot.current_node = ACEND_FindClosestReachableNode(self, NODE_DENSITY, NODE_ALL);

	
	if (self->bot.current_node == INVALID)
	{
		//Com_Printf("%s INVALID PATH: Cannot find current_node\n", __func__);
		self->bot.next_area_node = INVALID;
		return false;
	}
	else
	{
		self->bot.start_area = nodes[self->bot.current_node].area; // Area we first started from
		self->bot.current_area = nodes[self->bot.current_node].area; // Current area we're in
		self->bot.goal_area = nodes[goal_node].area; // Goal area to reach
		self->bot.next_area_counter = 0; // Keep track of which area is next, starting from the first area (current area)
		self->bot.next_area_node = self->bot.current_node;




		// If node is inside of the same (or final) area try to see if we can navigation there
		// Otherwise continue with trying to route to the goal_node's area
		if (self->bot.current_area == self->bot.goal_area)
		{
			{
				self->bot.next_area_nodes[0] = goal_node; // Last node
				self->bot.next_area_nodes_counter = 0; // Total nodes in next_area_nodes[]
				self->bot.next_area_nodes[1] = INVALID; // Terminate

				self->bot.goal_node = goal_node; // Set the goal node to reach
				self->bot.path_taken = 0; // Get rand path
				////self->bot.state = BOT_MOVE_STATE_NAV_NEXT;

				Com_Printf("%s Goal node[%d] is in the same area[%d] as your area [%d]\n", __func__, goal_node, self->bot.goal_area, self->bot.current_area);
				return true; // Success
			}
		}

	}




	/*
	// Pick a random area to visit
	// DO NOT DELETE, it will be useful later on
	//while (nav_area.goal_area == nav_area.start_area) // Pick a goal that isn't the same area as bot is in
	//	nav_area.goal_area = rand() % nav_area.total_areas; // Get rand goal
	// Get goal node within goal area
	for (int i = 0; i < numnodes; i++)
	{
		if (nodes[i].area == nav_area.goal_area)
		{
			nav_area.goal_node = nodes[i].nodenum; // Get first node in area
			//nav_area.goal_node = DFS_area_nodes[nav_area.goal_area][0]; // Get first node in area
			Com_Printf("%s Goal node [%d]\n", __func__, nav_area.goal_node);
			break;
		}
	}
	*/


	// Calculate all paths
	for (int i = 0; i < MAX_NAV_AREAS_PATHS; i++)
	{
		for (int a = 0; a < MAX_NAV_AREAS; a++)
		{
			nav_area.dfs_paths[i][a] = INVALID;
		}
	}
	nav_area.dfs_path_count = 0;
	memset(nav_area.dfs_visited, false, sizeof(nav_area.dfs_visited));

	nav_area.dfs_path[0] = 0;
	nav_area.dfs_len = 0;
	//nav_area.dfs_visited[0] = false;
	BOTLIB_DepthFirstSearch(self, self->bot.current_area, self->bot.goal_area); // Calculate all possible paths

	//Com_Printf("%s DFS_path_count >= %d\n", __func__, nav_area.dfs_path_count);

	//Com_Printf("%s total_areas[%d]  start[%d]  curr[%d]  goal[%d]  path_taken[%d]\n", __func__, nav_area.total_areas, nav_area.start_area, nav_area.current_area, nav_area.goal_area, nav_area.path_taken);

	// Print all paths
	/*
	if (nav_area.dfs_path_count)
	{
		for (int i = 0; i < nav_area.dfs_path_count; i++)
		{
			Com_Printf("%s [%d]Path: ", __func__, i);
			for (int a = 0; a < MAX_NAV_AREAS; a++)
			{
				if (nav_area.dfs_paths[i][a] == INVALID)
					break;

				Com_Printf("%d ", nav_area.dfs_paths[i][a]);
			}
			Com_Printf("\n");
		}
	}
	*/

	// Instead of picking a random path, pick the less used path...

	// Pick a random path
	if (nav_area.dfs_path_count) // Success
	{
		/*
		self->bot.goal_node = goal_node; // Set the goal node to reach
		self->bot.path_taken = rand() % nav_area.dfs_path_count; // Get rand path
		self->bot.state = BOT_MOVE_STATE_NAV_NEXT;

		// Precalculate all edge-to-edge nodes
		Com_Printf("%s Found a valid edge path [AREA][NODE]: [%d][%d] ", __func__, self->bot.current_area, self->bot.current_node);
		int prev_area = self->bot.current_area;
		int next_area;
		int next_node;
		for (int i = 0; i < MAX_NAV_AREAS; i++)
		{
			next_area = nav_area.dfs_paths[self->bot.path_taken][i];

			if (next_area == INVALID) // End of path
			{
				Com_Printf("[%d][%d] ", nodes[goal_node].area, goal_node);
				self->bot.next_area_nodes[i] = goal_node; // Last node
				self->bot.next_area_nodes_counter = i; // Total nodes in next_area_nodes[]
				self->bot.next_area_nodes[i + 1] = INVALID; // Terminate
				break;
			}
			else
			{
				next_node = BOTLIB_GetRandomEdgeConnection(prev_area, next_area);
				self->bot.next_area_nodes[i] = next_node;
				Com_Printf("[%d][%d] ", next_area, next_node);
			}

			prev_area = next_area;
		}
		Com_Printf("\n");
		*/

		//self->bot.next_area_node = BOTLIB_GetRandomEdgeConnection(self->bot.current_area, self->bot.next_area); // Get a random edge node
		//next_area_nodes

		BOTLIB_GetAreaPath(self, goal_node);

		return true; // Success
	}
	else // Failure
	{
		self->bot.path_taken = INVALID;
		//Com_Printf("%s NO VALID PATH from area %d to %d\n", __func__, self->bot.current_area, self->bot.goal_area);
		return false; // Faulure
	}

	return true; // Success
}

// 
qboolean BOTLIB_MakeAreaPath(edict_t* self, int goal_node, qboolean use_heatmap)
{
	self->bot.next_area_nodes_counter = 0;
	int prev_area = self->bot.current_area;
	int next_area;
	int next_node;
	qboolean debug = false;

	if (debug) Com_Printf("%s Found a valid edge path [AREA][NODE]: [%d][%d] ", __func__, self->bot.current_area, self->bot.current_node);
	for (int i = 0; i < MAX_NAV_AREAS; i++)
	{
		next_area = nav_area.dfs_paths[self->bot.path_taken][i];

		self->bot.area_heatmap[next_area] += 1; // Increase heatmap
		if (use_heatmap) // If we're avoiding an area
		{
			if (self->bot.area_heatmap[next_area] >= 3)
			{
				//Com_Printf("\n");
				//self->bot.area_heatmap[next_area] = 0; // Reset heatmap
				//return false; // Failure
			}
		}

		if (next_area == INVALID) // End of path
		{
			if (debug) Com_Printf("[%d][%d] ", nodes[goal_node].area, goal_node);
			self->bot.next_area_nodes[i] = goal_node; // Last node
			self->bot.next_area_nodes_counter = i + 1; // Total nodes in next_area_nodes[]
			self->bot.next_area_nodes[i + 1] = INVALID; // Terminate
			break;
		}
		else
		{
			next_node = BOTLIB_GetRandomEdgeConnection(prev_area, next_area);
			if (next_node == INVALID)
			{
				if (debug) Com_Printf("[%d][%d] ", next_area, next_node);
				if (debug) Com_Printf(" -- INVALID PATH\n");
				return false; // Failure to find connected edge connection
			}
			self->bot.next_area_nodes[i] = next_node;
			if (debug) Com_Printf("[%d][%d] ", next_area, next_node);
		}

		prev_area = next_area;
	}
	if (debug) Com_Printf("\n");

	return true; // Success
}


// Precalculate all edge-to-edge nodes
void BOTLIB_GetAreaPath(edict_t* self, int goal_node)
{
	self->bot.goal_node = goal_node; // Set the goal node to reach
	////self->bot.state = BOT_MOVE_STATE_NAV_NEXT;

	for (int i = 0; i < MAX_NAV_AREAS; i++)
	{
		self->bot.path_taken = rand() % nav_area.dfs_path_count; // Get rand path
		if (BOTLIB_MakeAreaPath(self, goal_node, false) == true) // Success
			break;
	}

	/*
	qboolean success = false;
	for (int i = 0; i < nav_area.dfs_path_count; i++)
	{
		self->bot.path_taken = i; // Cycle through paths
		success = BOTLIB_MakeAreaPath(self, goal_node, true);
		if (success)
			break;
	}
	if (success == false)
	{
		self->bot.path_taken = rand() % nav_area.dfs_path_count; // Get rand path
		BOTLIB_MakeAreaPath(self, goal_node, false);
	}
	*/
}

qboolean BOTLIB_GetNextAreaNode(edict_t *self)
{
	if (self->bot.next_area_nodes_counter == self->bot.next_area_counter)
	{
		Com_Printf("%s Successfully made a path to goal node [%d]\n", __func__, self->bot.goal_node);
		return false;
	}

	self->bot.current_node = ACEND_FindClosestReachableNode(self, NODE_DENSITY, NODE_ALL); // Update current node
	if (self->bot.current_node == INVALID || self->bot.goal_node == INVALID)
	{
		Com_Printf("%s INVALID PATH\n", __func__);
		self->bot.goal_node = INVALID;
		self->bot.state = BOT_MOVE_STATE_NAV; // Get new nav goal
		return false;
	}
	int prev_node = self->bot.current_node;
	if (self->bot.next_area_counter)
	{
		prev_node = self->bot.node_list[self->bot.node_list_count - 1];
		//prev_node = self->bot.next_area_nodes[self->bot.next_area_counter - 1];
	}
	int next_node = self->bot.next_area_nodes[self->bot.next_area_counter];
	if (next_node != INVALID)
	{
		//if (BOTLIB_DijkstraAreaPath(self, prev_node, next_node, false, nodes[prev_node].area, self->bot.next_area_counter))
		if (BOTLIB_DijkstraPath(self, prev_node, next_node, false))
		{
			self->bot.next_area_node = next_node;
			self->bot.next_area_counter++;

			//Com_Printf("%s [%d] prev_node[%d] prev_area[%d] next_node[%d] next_area[%d] curr[%d] goal[%d]\n", __func__, self->bot.next_area_counter, prev_node, nodes[prev_node].area, next_node, nodes[next_node].area, self->bot.current_node, self->bot.goal_node);

			//if (self->bot.goal_node == nodes[next_node].nodenum)
			//	Com_Printf("%s Successfully made a path to goal node [%d]\n", __func__, self->bot.goal_node);

			if (next_node == self->bot.goal_node) // Reached goal node
			{
				self->bot.current_node = self->bot.node_list[0];
				self->bot.next_node = self->bot.node_list[1];
				self->node_timeout = 0;
				self->bot.state = BOT_MOVE_STATE_MOVE;
				return false;
			}

			return true;
		}
		else
		{
			//Com_Printf("%s Could not visit node -- failed to reach prev_node[%d] prev_area[%d] next_node[%d] next_area[%d] goal[%d]\n", __func__, prev_node, nodes[prev_node].area, next_node, nodes[next_node].area, self->bot.goal_node);
			self->bot.goal_node = INVALID;
			self->bot.state = BOT_MOVE_STATE_NAV; // Get new nav goal
			return false;
		}
	}

	return false;

	/*
	int last_node = self->bot.next_area_nodes[self->bot.next_area_nodes_counter];
	float dist = VectorDistance(nodes[self->bot.current_node].origin, nodes[last_node].origin);
	if ( dist < 128 )
	{
		//Com_Printf("%s Success, reached goal node[%d] from node[%d] dist[%f]\n", __func__, self->bot.goal_node, self->bot.current_node, dist);
		self->bot.goal_node = INVALID;
		self->bot.state = BOT_MOVE_STATE_NAV; // Get new nav goal
		return true;
	}
	*/

	//Com_Printf("%s Failed to reach next node [%d] curr_node[%d] goal[%d]\n", __func__, next_node, self->bot.current_node, self->bot.goal_node);


#if 0



	if (self->bot.path_taken == INVALID)
	{
		Com_Printf("%s No valid paths found\n", __func__);
		self->bot.goal_node = INVALID;
		self->bot.state = BOT_MOVE_STATE_NAV; // Get new nav goal
		return;
	}

	/*
	float dist = 999999; 
	if (nav_area.next_area_node != INVALID)
	{
		dist = VectorDistance(nodes[nav_area.next_area_node].origin, nodes[self->bot.current_node].origin);
		if (dist > 256.0f)
			return;
	}
	*/

	// Update current area
	self->bot.current_area = nodes[self->bot.current_node].area;

	 // Update next area
	self->bot.next_area = nav_area.dfs_paths[self->bot.path_taken][self->bot.next_area_counter];
	self->bot.next_area_counter++;

	// Check if final area reached
	if (self->bot.next_area == INVALID)
	{
		if (self->bot.goal_node != INVALID && BOTLIB_CanVisitNode(self, nodes[self->bot.goal_node].nodenum, false, nodes[self->bot.current_node].area))
		{
			Com_Printf("%s Goal area reached. Heading for goal node [%d] within the final area [%d]\n", __func__, self->bot.goal_node, self->bot.current_area);
			return;
		}
		else
		{
			Com_Printf("%s Failed to reach final goal node[%d]: g_area[%d], c_area[%d], n_area[%d]\n", __func__, self->bot.goal_node, self->bot.goal_area, self->bot.current_area, self->bot.next_area);
			self->bot.goal_node = INVALID;
			self->bot.state = BOT_MOVE_STATE_NAV; // Get new nav goal
			return;
		}
	}

	//	Com_Printf("%s c_area[%d] n_area[%d] g_area[%d]\n", __func__, self->bot.current_area, self->bot.next_area, self->bot.goal_area);

	/*
	Com_Printf("%s Path taken: ", __func__);
	for (int a = 0; a < MAX_NAV_AREAS; a++)
	{
		if (nav_area.dfs_paths[self->bot.path_taken][a] == INVALID)
			break;

		Com_Printf("%d ", nav_area.dfs_paths[self->bot.path_taken][a]);
	}
	Com_Printf("\n");
	*/


	//BOTLIB_UpdateAllAreaEdges(); // Update edge connections
	self->bot.next_area_node = BOTLIB_GetRandomEdgeConnection(self->bot.current_area, self->bot.next_area); // Get a random edge node
	//Com_Printf("%s c_node[%d] n_node[%d] c_area[%d] n_area[%d] g_area[%d] path_taken[%d]\n", __func__, self->bot.current_node, self->bot.next_area_node, self->bot.current_area, self->bot.next_area, self->bot.goal_area, self->bot.path_taken);
	//Com_Printf("%s goal_area[%d]  current_area[%d] --> next_area[%d]\n", __func__, self->bot.goal_area, self->bot.current_area, self->bot.next_area);

	if (self->bot.next_area_node != INVALID)
	{
		{
			Com_Printf("%s heading to next node[%d] area[%d] goal[%d]\n", __func__, nodes[self->bot.next_area_node].nodenum, self->bot.next_area, self->bot.goal_node);
			return;
		}
	}

	Com_Printf("%s Failed to reach NextAreaNode -- goal N[%d] A[%d] -- curr N[%d] A[%d] -- next N[%d] A[%d] \n", __func__, self->bot.goal_node, self->bot.goal_area, self->bot.current_node, self->bot.current_area, self->bot.next_area_node, self->bot.next_area);
#endif
}

// Stores all the nodes within an area that connect to an external area (edge nodes)
// 1) Wipe old edge data
// 2) Find and store edge nodes
void BOTLIB_UpdateAllAreaEdges(void)
{
	for (int a = 0; a < MAX_NAV_AREAS; a++)
	{
		for (int e = 0; e < MAX_NAV_AREAS_EDGES; e++)
		{
			DFS_area_edges[a][e] = INVALID;
		}
	}

	int targetNode;
	for (int i = 0; i < numnodes; i++)
	{
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			targetNode = nodes[i].links[l].targetNode;
			if (nodes[i].area != nodes[targetNode].area) // If node links to a node outside of its own area
			{
				for (int e = 0; e < MAX_NAV_AREAS_EDGES; e++) // Search area edges
				{
					if (DFS_area_edges[nodes[i].area][e] == INVALID) // Find free spot to store a new edge
					{
						//Com_Printf("%s area[%d to %d] node[%d to %d]\n", __func__, nodes[i].area, nodes[targetNode].area, i, targetNode);
						DFS_area_edges[nodes[i].area][e] = targetNode; // Store the edge node
						break;
					}
				}
			}
		}
	}
}

// Get a random edge node from two connected areas
// Returns a random edge node that is inside the second area (so the bot traverses just inside the next area)
int BOTLIB_GetRandomEdgeConnection(int area_1, int area_2)
{
	int a2n; // Area 2 node
	int ec = 0; // Edge counter
	int edges[MAX_NAV_AREAS_EDGES] = { INVALID }; // Store the edges that connect from A1 to A2

	// Find and store all connected nodes from A1 to A2
	for (int e = 0; e < MAX_NAV_AREAS_EDGES; e++) // Search area edges
	{
		if (DFS_area_edges[area_1][e] == INVALID) // End of edges stored
			break;

		a2n = DFS_area_edges[area_1][e];
		if (nodes[a2n].area == area_2) // Find all areas that connect from A1 to A2
		{
			//Com_Printf("%s area[%d to %d] node[%d] counter[%d]\n", __func__, area_1, area_2, a2n, ec);
			edges[ec++] = a2n; // Store the area_2 node
		}
	}

	if (ec)
		return edges[rand() % ec]; // Return a random edge node
	else
		return INVALID; // No connected edge nodes found
}

// Finds ALL possible paths from current to destination using the Depth-First Search (DFS) algorithm
void BOTLIB_DepthFirstSearch(edict_t* self, int current, int destination)
{
	if (current == destination)
	{
		if (nav_area.dfs_path_count >= MAX_NAV_AREAS_PATHS)
		{
			//Com_Printf("%s ERROR: Cannot add to DFS_paths[] because DFS_path_count >= %d\n", __func__, MAX_NAV_AREAS_PATHS);
			return;
		}
		if (nav_area.dfs_len >= MAX_NAV_AREAS)
		{
			Com_Printf("%s ERROR: Cannot add to DFS_paths[] because DFS_len >= %d\n", __func__, MAX_NAV_AREAS);
			return;
		}

		if (nav_area.dfs_len) // If there's an actual path
		{
			// Check if path passes through itself (loops back and touches the starting area again)
			// Don't cross the streams! It would be very bad! Egon.
			for (int i = 0; i < nav_area.dfs_len; i++)
			{
				if (self->bot.start_area == nav_area.dfs_path[i]) // If path crosses start_area again
				{
					return; // Reject path
				}

				for (int j = 0; j < nav_area.dfs_len; j++)
				{
					if (i == j) continue;

					if (nav_area.dfs_path[j] == nav_area.dfs_path[i]) // If path crosses same area twice
					{
						return; // Reject path
					}
				}
			}


			for (int i = 0; i < nav_area.dfs_len; i++)
			{
				nav_area.dfs_paths[nav_area.dfs_path_count][i] = nav_area.dfs_path[i]; // Copy from tmp path to full path array
			}
			nav_area.dfs_path_count++;
		}
		
		return;
	}
	for (int i = 0; i < MAX_NAV_AREAS; i++)
	{
		if (nav_area.adjacency_matrix[current][i] != INVALID && !nav_area.dfs_visited[i])
		{
			nav_area.dfs_path[nav_area.dfs_len++] = i; // Copy to tmp path
			nav_area.dfs_visited[i] = true; // Visited
			BOTLIB_DepthFirstSearch(self, i, destination); // Recursive search (cycles)
			nav_area.dfs_len--; // Backtrack
			nav_area.dfs_visited[i] = false; // Unvisit
		}
	}
}

// Check if area already exists
qboolean BOTLIB_AreaExists(int area_num)
{
	for (int i = 0; i < numnodes; i++)
	{
		if (nodes[i].area == area_num)
		{
			return true; // Area exists
		}
	}
	return false; // Area does not exist
}
// Attempts to automatically add areas to map
void BOTLIB_AutoArea(edict_t* self)
{
	int curr_area_num = 0;
	for (int i = 0; i < numnodes; i++)
	{
		if (nodes[i].area == 0)
		{
			self->bot.walknode.selection_node_count = 0;
			BOTLIB_GroupConnectedNodeArea(self, i); // Try grouping nodes from this node

			if (self->bot.walknode.selection_node_count)
			{
				//Check if area exists
				for (; curr_area_num < MAX_NAV_AREAS; curr_area_num++)
				{
					if (BOTLIB_AreaExists(curr_area_num) == false)
						break;
				}
				if (curr_area_num + 1 >= MAX_NAV_AREAS)
				{
					Com_Printf("%s WARNING: Cannot add more areas, maximum allowed %d\n", __func__, MAX_NAV_AREAS);
					break;
				}
				// Found a free area
				for (int s = 0; s < self->bot.walknode.selection_node_count; s++)
				{
					nodes[self->bot.walknode.selection_nodes[s]].area = curr_area_num;
					nodes[self->bot.walknode.selection_nodes[s]].area = curr_area_num;
				}
			}
		}
	}

	if (curr_area_num)
	{
		BOTLIB_FreeAreaNodes();
		BOTLIB_InitAreaNodes();
		BOTLIB_InitAreaConnections();
	}
}

// Randomize area colors
void BOTLIB_RandomizeAreaColors(void)
{
	int color;
	for (int i = 0; i < MAX_NAV_AREAS; ++i)
	{
		// Try to randomize colors while keeping at least one of the R,G,B values above 128+
		int rng = rand() % 3;
		if (rng == 0)
			color = MakeColor((rand() % 255), (rand() % 255), (rand() % 128) + 128, 255); // Randomize color
		else if (rng == 1)
			color = MakeColor((rand() % 255), (rand() % 128) + 128, (rand() % 255), 255); // Randomize color
		else
			color = MakeColor((rand() % 128) + 128, (rand() % 255), (rand() % 255), 255); // Randomize color

		for (int n = 0; n < MAX_NAV_AREAS_NODES; n++)
		{
			if (nav_area.area_nodes[i][n] == INVALID)
				break;

			nodes[nav_area.area_nodes[i][n]].area_color = color;
		}
	}
}

// ====================================================================================
// ====================================================================================
// Create local area nodes memory alloc
int total_local_area_nodes;
qboolean* local_area_nodes;
qboolean BOTLIB_MallocLocalAreaNodes(void)
{
	total_local_area_nodes = 0;
	local_area_nodes = NULL;

	//nodes = (node_t*)malloc(sizeof(node_t) * (numnodes + 1)); // Alloc memory
	local_area_nodes = (qboolean*)malloc(sizeof(local_area_nodes) * (numnodes + 1));
	if (local_area_nodes == NULL) 
	{
		Com_Printf("%s Memory allocation failed for local_area_nodes\n", __func__);
		local_area_nodes = NULL;
		return false;
	}

	for (int i = 0; i < numnodes; i++)
	{
		local_area_nodes[i] = false; // Init to false
	}

	return true; // Success
}
// Free local area nodes memory alloc
void BOTLIB_FreeLocalAreaNodes(void)
{
	if (local_area_nodes)
	{
		free(local_area_nodes);
		local_area_nodes = NULL; // Nullify dangling pointer
	}
}
// A recurrsive function that finds all nodes that are connected and pathed to the initial `start_node` and are of the same area num
void BOTLIB_GroupConnectedNodeArea_r(edict_t* self, int next_node) //, vec3_t normal)
{
	for (int i = 0; i < numnodes; i++)
	{
		if (local_area_nodes[i] == true)
			continue;

		if (nodes[i].area == nodes[next_node].area)
		{
			for (int l = 0; l < nodes[i].num_links; l++)
			{
				if (nodes[i].links[l].targetNode == next_node)
				{
					if (self->bot.walknode.selection_node_count >= MAX_NAV_AREAS_NODES)
						break;

					// Check if node already included in selection
					qboolean added = false;
					for (int s = 0; s < self->bot.walknode.selection_node_count; s++)
					{
						if (self->bot.walknode.selection_nodes[s] == i)
						{
							added = true;
							break;
						}
					}
					if (added)
						continue; // Skip adding because we already have it

					// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
					// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

					// Need to test if the two nodes are on the same plane/normal/height/distance

					if (VectorDistance(nodes[i].origin, nodes[self->bot.walknode.selection_nodes[0]].origin) > 1024)
						continue;

					// Check hight diff of connected node - ignore nodes with large differences
					//Com_Printf("%s FABS[%f]\n", __func__, fabs(nodes[i].origin[2] - nodes[next_node].origin[2])); 
					if (fabs(nodes[i].origin[2] - nodes[next_node].origin[2]) > 32)
						continue;

					// Only nodes on the same normal - with a small epsilon
					if (BOTLIB_VectorCompare(nodes[i].normal, nodes[next_node].normal, 0.1) == false)
						continue;


					//Com_Printf("%s [%f %f %f] vs [%f %f %f]\n", __func__, nodes[next_node].normal[0], nodes[next_node].normal[1], nodes[next_node].normal[2], nodes[i].normal[0], nodes[i].normal[1], nodes[i].normal[2]);
					
					// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
					// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

					local_area_nodes[next_node] = true; // Flag node as true
					//total_local_area_nodes++;

					self->bot.walknode.selection_nodes[self->bot.walknode.selection_node_count] = i;
					self->bot.walknode.selection_node_count++;

					BOTLIB_GroupConnectedNodeArea_r(self, i); // Scan the connected node
				}
			}
		}
	}
}

void BOTLIB_GroupConnectedNodeArea(edict_t* self, int start_node)
{
	if (BOTLIB_MallocLocalAreaNodes() == false) // Alloc memory
		return; // Failure

	local_area_nodes[start_node] = true; // Initiate starting node to true
	//total_local_area_nodes++;

	/*
	trace_t tr = gi.trace(tv(nodes[start_node].origin[0], nodes[start_node].origin[1], nodes[start_node].origin[2] + 32), NULL, NULL, tv(nodes[start_node].origin[0], nodes[start_node].origin[1], nodes[start_node].origin[2] - 256), NULL, MASK_SHOT);
	if (tr.fraction < 1.0)
	{
		VectorCopy(tr.plane.normal, nodes[start_node].normal);
	}

	Com_Printf("%s [%f %f %f]\n", __func__, tr.plane.normal[0], tr.plane.normal[1], tr.plane.normal[2]);
	*/

	//BOTLIB_SetAllNodeNormals(); // Set all the normals

	BOTLIB_GroupConnectedNodeArea_r(self, start_node); // Recurrsively check all nodes

	//total_local_area_nodes
	//Com_Printf("%s total_local_area_nodes[%d]\n", __func__, total_local_area_nodes);

	//for (int i = 0; i < numnodes; i++)
	{
		//if (local_area_nodes[i] == true)
		{
		}
	}

	BOTLIB_FreeLocalAreaNodes(); // Free memory
}
// ====================================================================================
// ====================================================================================

//rekkie -- Dijkstra Area Pathing -- s
// Currently if path_randomization is enabled, the bot may not be able to reach its target,
// therefore it's only really used when heading to a random node.
// Area: specify the area we're working with; only searching nodes within this area
// build_new_path: If we're building a new path or adding to an existing path
qboolean BOTLIB_DijkstraAreaPath(edict_t* ent, int from, int to, qboolean path_randomization, int area, qboolean build_new_path)
{
	//Com_Printf("%s from[%d] to[%d]\n", __func__, from, to);

	// Sanity check
	if (from == INVALID || to == INVALID || area == INVALID)
		return false;

	// Check for null pointers
	if (nav_area.area_nodes == NULL || nav_area.area_nodes[0] == NULL)
		return false;

	//if (build_new_path)
	{
		//ent->bot.node_list_count = 0; // Reset the list of nodes to zero
		//ent->bot.node_list_current = 0; // Set the starting point to zero
	}

	AntInitSearch(ent); // Clear out the path storage

	for (int i = 0; i < numnodes; i++)
		nodeweight[i] = NAV_INFINITE;

	int	newNode = INVALID; // Stores the node being tested
	int atNode = from; // Current node we're visiting
	botlib_sll_t openList; // Locally declared OPEN list
	openList.head = openList.tail = NULL; // Init the list

	float weight; // Weight of the node we're visiting
	nodeweight[atNode] = 0; // Set the weight to 0 (distance from self to self is 0)
	nodefrom[atNode] = atNode; // Set the parent node to itself
	//nodeused[atNode] = true; // Add the starting node to the visited CLOSED list
	SLLpush_back(&openList, from); // Store it

	//int searched_nodes = 0;

	while (!SLLempty(&openList) && newNode != to) // While there are nodes on the OPEN list
	{
		atNode = SLLfront(&openList); // Get the next node
		if (atNode == to) // If the next node is the goal node
		{
			//Com_Printf("%s [%d] next node found a path\n", __func__, level.framenum);
			break; // We found a path
		}

		//searched_nodes++;
		//Com_Printf("%s NODE[%d] AREAS: ", __func__, atNode);
//#if 0
		// Find the node with the lowest weight
		float lowest_cost = NAV_INFINITE;
		int lowest_node = INVALID;
		for (int i = 0; i < nodes[atNode].num_links; i++) // Look at each link from this node
		{
			newNode = nodes[atNode].links[i].targetNode; // Get the next linked node

			if (newNode == INVALID)
				continue;

			// Only search in current area
			if (newNode != to && nodes[newNode].area != area)
				continue;

			//Com_Printf(" %d ", nodes[newNode].area);

			if (nodes[atNode].links[i].targetNodeType == NODE_POI_LOOKAT) // POI look at nodes are not real links
				continue;

			// Check if the node can be seen by enemy's path
			//if (BOTLIB_NodeCanSeeEnemyPath(ent, atNode)) continue;

			if (path_randomization)
			{
				// Consider skipping this node if it has many links and its weight is high
				if (nodes[newNode].num_links > 3 && nodes[newNode].weight > random())
					continue;

				// [1] Less expensive
				// Randomize paths
				if (newNode != to && random() <= 0.2) // how often we skip checking a linked node
					continue;

				// [2] Expensive
				// Try to occasionally break up paths, expensive operation
				/*
				if (random() < 0.01)
				{
					// Check if node is free, otherwise check next link
					if (Botlib_Nav_NodeInUse(ent, newNode) == false)
						if (random() < 0.1)
							continue;
				}
				*/
			}

			if (nodeused[newNode] == false) // If the node has not been visited (CLOSED LIST)
			{
				if (nodeweight[newNode] == NAV_INFINITE)
				{
					lowest_node = INVALID;
					break;
				}

				if (nodeweight[newNode] < lowest_cost)
				{
					lowest_cost = nodeweight[newNode];
					lowest_node = newNode;
					weight = nodeweight[atNode] + nodes[atNode].links[i].cost;
				}
			}
		}
		//Com_Printf("\n");

		// Use the shortest path
		if (lowest_node != INVALID)
		{
			// If weight is less than the weight of the new node
			if (weight < nodeweight[lowest_node])
			{
				if (lowest_node != from && lowest_node != to)
				{
					// Check if the node can be seen by enemy's path
					//if (BOTLIB_NodeCanSeeEnemyPath(ent, atNode)) continue;

					if (path_randomization)
					{
						// [1] Less expensive
						// Randomize paths
						if (lowest_node != to && random() <= 0.2) // how often we skip checking a linked node
							continue;
					}
				}

				nodeweight[lowest_node] = weight; // Update the weight
				nodefrom[lowest_node] = atNode; // Update the parent node (open list)
				SLLpush_back(&openList, lowest_node); // Store it
				//Com_Printf("%s lowest_node[%d]\n", __func__, lowest_node);
			}

			if (lowest_node == to) // If node being linked is the goal node
			{
				//Com_Printf("%s [%d] lowest_node found a path\n", __func__, level.framenum);
				break; // We found a path
			}
		}
		else
//#endif
		{
			for (int i = 0; i < nodes[atNode].num_links; i++) // Look at each link from this node
			{
				newNode = nodes[atNode].links[i].targetNode; // Get the next linked node

				if (newNode == INVALID)
					continue;

				// Only search in current area
				if (newNode != to && nodes[newNode].area != area)
					continue;

				if (nodes[atNode].links[i].targetNodeType == NODE_POI_LOOKAT) // POI look at nodes are not real links
					continue;
				

				// Get the weight of the node we're visiting + the cost to the new node
				weight = nodeweight[atNode] + nodes[atNode].links[i].cost;

				if (nodeused[newNode] == false) // If the node has not been visited (CLOSED LIST)
				{
					// If weight is less than the weight of the new node
					if (weight < nodeweight[newNode])
					{
						// Check if the node can be seen by enemy's path
						//if (BOTLIB_NodeCanSeeEnemyPath(ent, atNode)) continue;

						// Consider skipping this node if it has many links and its weight is high
						if (nodes[newNode].num_links > 3 && nodes[newNode].weight > random())
							continue;

						if (path_randomization)
						{
							// [1] Less expensive
							// Randomize paths
							if (newNode != to && random() <= 0.2) // how often we skip checking a linked node
								continue;
						}

						nodeweight[newNode] = weight; // Update the weight
						nodefrom[newNode] = atNode; // Update the parent node (open list)
						SLLpush_back(&openList, newNode); // Store it
					}
				}

				if (newNode == to) // If node being linked is the goal node
				{
					//Com_Printf("%s [%d] normal found a path\n", __func__, level.framenum);
					break; // We found a path
				}

			}
		}
		SLLpop_front(&openList); // Remove atNode from the OPEN List
		nodeused[atNode] = true;  // Mark node as visited (CLOSED LIST)
	}

	//Com_Printf("%s searched_nodes[%d]\n", __func__, searched_nodes);

	// Free up the memory we allocated
	SLLdelete(&openList);

	// Optimise stored path with this new information
	if (newNode == to)
	{
		// Make the path using the fromnode array pushing node numbers on in reverse order so we can SLLpop_front them back later
		SLLpush_front(&ent->pathList, newNode);

		// This happens when a bot dies and respawns, nodefrom[newNode] spits out INVALID. Check if INVALID to avoid accessing [-1] array
		////if (nodefrom[newNode] != INVALID)
		{
			////path_table[nodefrom[newNode]][newNode] = newNode; // Set the 'newNode' path in node array because this is shortest path
			//Com_Printf("%s path_table[ nodefrom[%d] ] [%d] = %d\n", __func__, newNode, newNode, newNode);
		}

		//Com_Printf("%s path_table[ nodefrom[%d] ] [%d] = %d\n", __func__, newNode, newNode, newNode);
		//int prev_newNode = newNode;

		// We earlier set our start node to INVALID to set up the termination
		// Check if there is a path, and it's not the node we're standing on (safety check)
		while ((newNode = nodefrom[newNode]) != INVALID && (newNode != from))
		{
			//Com_Printf("%s %d = nodefrom[%d]\n", __func__, newNode, prev_newNode);
			//prev_newNode = newNode;

			// The bot has taken this node so increase its weight so other bots will consider skipping this node if its weight is high
			if (nodes[newNode].num_links > 3)
			{
				nodes[newNode].weight += 0.1;
				if (nodes[newNode].weight > 0.5) // Limit max weight
					nodes[newNode].weight = 0; // Reset back to normal weight
				if (nodes[newNode].weight < 0) // Sanity check
					nodes[newNode].weight = 0; // Reset back to normal weight
			}

			SLLpush_front(&ent->pathList, newNode); // Push it onto the pathlist
			////path_table[nodefrom[newNode]][to] = newNode; // Set the path in the node array to match this shortest path

			//Com_Printf("%s path_table[ nodefrom[%d][%d] = %d\n", __func__, newNode, to, newNode);
		}

		//Com_Printf("%s EXIT PATH\n\n", __func__);

		// Each time a path is found, make a copy
		ent->bot.node_list_count = BOTLIB_SLL_Query_All_Nodes(ent, &ent->pathList, ent->bot.node_list, MAX_NODELIST); // Retrieve the nodes in the list
		ent->bot.node_list_current = 0;
		if (ent->bot.node_list_count) // Set the current and next nodes
		{
			ent->bot.current_node = ent->bot.node_list[0];
			ent->bot.next_node = ent->bot.node_list[1];
		}		
		ent->bot.node_random_path = path_randomization; // Note down if the bot was taking a random or direct path

		if (0)
		{
			if (1)
			{
				Com_Printf("%s s[%d] g[%d] node_list[", __func__, from, to);
				for (int i = 0; i < ent->bot.node_list_count; i++)
				{
					//Com_Printf(" %d[%.1f] ", ent->bot.node_list[i], nodes[ent->bot.node_list[i]].weight);
					Com_Printf(" %d ", ent->bot.node_list[i]);
				}
				Com_Printf(" ]\n");
			}
			else
				Com_Printf("%s from[%d] to[%d]\n", __func__, from, to);
			//Com_Printf("%s found a path\n", __func__);
		}

		if (SLLempty(&ent->pathList))
			return false; // Failure

		return true; // Success
	}

	// If we get to this point, it means our path failed
	// If path_randomization was true, then try again without it
	if (path_randomization) //If using rand pathing, and it fails, try again *ONCE* without it
	{
		BOTLIB_DijkstraAreaPath(ent, from, to, false, area, build_new_path);
	}
	// Else: just fail it completely
	{
		//Com_Printf("%s failed to find a path from %d to %d\n", __func__, from, to);
		return false; // Failure
	}
}
//rekkie -- Dijkstra Area Pathing -- e

// ---------------------------------------------------------------------------
// Directed-graph reachability. A node's forward-reachable set (BFS over links,
// same link filter as the Dijkstra) is cached per source node and dropped when
// the graph changes (BOTLIB_NAV_GraphChanged). Goal pickers use it to skip
// goals the pathfinder cannot reach instead of failing a Dijkstra per request.
// ---------------------------------------------------------------------------
#define NAV_REACH_CACHE 64	// by view too (bot_gapj): every bot its own
static int nav_graph_gen = 1;
static struct { int node, gen, nodes; unsigned long long view; } nav_reach_cache[NAV_REACH_CACHE];
static byte nav_reach_set[NAV_REACH_CACHE][MAX_PNODES];
static int nav_reach_next = 0;

void BOTLIB_NAV_GraphChanged(void)
{
	nav_graph_gen++;
}

const byte *BOTLIB_NAV_ReachableFrom(int node)
{
	static int queue[MAX_PNODES];
	const unsigned long long view = BOTLIB_GapViewId();
	if (node < 0 || node >= numnodes || numnodes > MAX_PNODES)
		return NULL;
	for (int c = 0; c < NAV_REACH_CACHE; c++)
		if (nav_reach_cache[c].node == node && nav_reach_cache[c].gen == nav_graph_gen && nav_reach_cache[c].nodes == numnodes && nav_reach_cache[c].view == view)
			return nav_reach_set[c];

	int slot = nav_reach_next;
	nav_reach_next = (nav_reach_next + 1) % NAV_REACH_CACHE;
	byte *seen = nav_reach_set[slot];
	memset(seen, 0, numnodes);
	int qh = 0, qt = 0;
	seen[node] = 1;
	queue[qt++] = node;
	while (qh < qt)
	{
		int n = queue[qh++];
		for (int l = 0; l < nodes[n].num_links; l++)
		{
			int t = nodes[n].links[l].targetNode;
			if (t < 0 || t >= numnodes || seen[t] || nodes[n].links[l].targetNodeType == NODE_POI_LOOKAT)
				continue;
			seen[t] = 1;
			queue[qt++] = t;
		}
	}
	nav_reach_cache[slot].node = node;
	nav_reach_cache[slot].gen = nav_graph_gen;
	nav_reach_cache[slot].nodes = numnodes;
	nav_reach_cache[slot].view = view;
	return seen;
}

// Node in the largest strongly connected component (the part of the map a bot
// can get to and back from), cached per graph generation
qboolean BOTLIB_NAV_InCore(int node)
{
	static struct { int comp[MAX_PNODES], core, at, gen, nn; } part[2];	// [1] = with every line of a "view" file
	const unsigned long long view = BOTLIB_GapViewId();
	if (node < 0 || node >= numnodes || numnodes > MAX_PNODES)
		return false;
	for (int v = 0; v <= (view != 0); v++)
	{
		if (part[v].gen == nav_graph_gen && part[v].nn == numnodes)
			continue;
		static int size[MAX_PNODES];
		int *comp = part[v].comp;
		if (view)
			BOTLIB_GapViewSet(v ? BOTLIB_GapViewAll() : 0);
		int nc = BOTLIB_NAV_ComputeSCC(comp);
		BOTLIB_GapViewSet(view);
		memset(size, 0, sizeof(int) * (nc > 0 ? nc : 1));
		for (int i = 0; i < numnodes; i++) if (comp[i] != INVALID) size[comp[i]]++;
		part[v].core = INVALID;
		for (int c = 0, best = 0; c < nc; c++) if (size[c] > best) { best = size[c]; part[v].core = c; }
		part[v].at = INVALID;
		for (int i = 0; i < numnodes && part[v].at == INVALID; i++) if (comp[i] != INVALID && comp[i] == part[v].core) part[v].at = i;
		part[v].gen = nav_graph_gen; part[v].nn = numnodes;
	}
	if (part[0].core != INVALID && part[0].comp[node] == part[0].core)
		return true;
	// a place only the lines lead to: for the bot whose own lines go there
	return view && part[1].core != INVALID && part[1].comp[node] == part[1].core && part[0].at != INVALID && BOTLIB_NAV_CanReach(part[0].at, node);
}

// Node in the largest dry strongly connected component (reachable from the rest of the land
// without swimming and back); false for water nodes and for pockets only a swim leaves
qboolean BOTLIB_NAV_InDryCore(int node)
{
	static struct { int comp[MAX_PNODES], core, at, gen, nn; } part[2];	// [1] = with every line of a "view" file
	const unsigned long long view = BOTLIB_GapViewId();
	if (node < 0 || node >= numnodes || numnodes > MAX_PNODES)
		return false;
	for (int v = 0; v <= (view != 0); v++)
	{
		if (part[v].gen == nav_graph_gen && part[v].nn == numnodes)
			continue;
		static int size[MAX_PNODES];
		int *comp = part[v].comp;
		if (view)
			BOTLIB_GapViewSet(v ? BOTLIB_GapViewAll() : 0);
		int nc = BOTLIB_NAV_ComputeSCCDry(comp);
		BOTLIB_GapViewSet(view);
		memset(size, 0, sizeof(int) * (nc > 0 ? nc : 1));
		for (int i = 0; i < numnodes; i++) if (comp[i] != INVALID) size[comp[i]]++;
		part[v].core = INVALID;
		for (int c = 0, best = 0; c < nc; c++) if (size[c] > best) { best = size[c]; part[v].core = c; }
		part[v].at = INVALID;
		for (int i = 0; i < numnodes && part[v].at == INVALID; i++) if (comp[i] != INVALID && comp[i] == part[v].core) part[v].at = i;
		part[v].gen = nav_graph_gen; part[v].nn = numnodes;
	}
	if (part[0].core != INVALID && part[0].comp[node] == part[0].core)
		return true;
	// a place only the lines lead to: for the bot whose own lines go there
	return view && part[1].core != INVALID && part[1].comp[node] == part[1].core && part[0].at != INVALID && BOTLIB_NAV_CanReach(part[0].at, node);
}

qboolean BOTLIB_NAV_CanReach(int from, int to)
{
	if (to < 0 || to >= numnodes)
		return false;
	const byte *set = BOTLIB_NAV_ReachableFrom(from);
	return set && set[to];
}

// Strongly connected components (iterative Tarjan). comp[] receives a component
// id per node (INVALID for unused nodes); returns the number of components.
static int nav_scc(int *comp, qboolean dry)
{
	int n = numnodes, ncomp = 0, counter = 0;
	int *index = malloc(sizeof(int) * n), *low = malloc(sizeof(int) * n);
	int *stack = malloc(sizeof(int) * n), *cs = malloc(sizeof(int) * n), *ci = malloc(sizeof(int) * n);
	byte *onstack = calloc(n, 1);
	int sp = 0, cp = 0;
	for (int i = 0; i < n; i++) { index[i] = -1; comp[i] = INVALID; }
	for (int root = 0; root < n; root++)
	{
		if (index[root] != -1 || !nodes[root].inuse || (dry && nodes[root].type == NODE_WATER))
			continue;
		cs[cp] = root; ci[cp++] = 0;
		index[root] = low[root] = counter++;
		stack[sp++] = root; onstack[root] = 1;
		while (cp > 0)
		{
			int v = cs[cp - 1];
			if (ci[cp - 1] < nodes[v].num_links)
			{
				int l = ci[cp - 1]++;
				int w = nodes[v].links[l].targetNode;
				if (w < 0 || w >= n || nodes[v].links[l].targetNodeType == NODE_POI_LOOKAT || !nodes[w].inuse || (dry && nodes[w].type == NODE_WATER))
					continue;
				if (index[w] == -1)
				{
					index[w] = low[w] = counter++;
					stack[sp++] = w; onstack[w] = 1;
					cs[cp] = w; ci[cp++] = 0;
				}
				else if (onstack[w] && index[w] < low[v])
					low[v] = index[w];
			}
			else
			{
				if (low[v] == index[v])
				{
					int w;
					do { w = stack[--sp]; onstack[w] = 0; comp[w] = ncomp; } while (w != v);
					ncomp++;
				}
				cp--;
				if (cp > 0 && low[v] < low[cs[cp - 1]])
					low[cs[cp - 1]] = low[v];
			}
		}
	}
	free(index); free(low); free(stack); free(cs); free(ci); free(onstack);
	return ncomp;
}

int BOTLIB_NAV_ComputeSCC(int *comp)
{
	return nav_scc(comp, false);
}

// The same without water nodes: what a bot that never swims can reach and come back from
int BOTLIB_NAV_ComputeSCCDry(int *comp)
{
	return nav_scc(comp, true);
}

// bot_sinkexit (#442): a sink is nodes a bot can reach and whose links never lead back to the largest SCC (wizs: the 16-32 u ledge
// round the shaft, x 256..624 y -768..-512 z -352; ladder 378 on the north wall passes it, its rungs unlinked from the ledge). Each
// sink node that has a core rung 0-48 u above it within reach, in hull sight, gets one link onto the lowest of the nearest. A ladder node as the next
// node skips the fall guard, and the routes from the ledge then go up or down the ladder. Node ids differ per load (#418).
#define SINKEXIT_MAX 16
#define SINKEXIT_XY 128.f
static int se_num, se_from[SINKEXIT_MAX], se_to[SINKEXIT_MAX];
static byte se_reach[MAX_PNODES];	// at load: node reaches the core
static int se_tries, se_climbs, se_exits, se_state[MAX_EDICTS], se_link[MAX_EDICTS];
SEAT_STATE(se_state, 0)
SEAT_STATE(se_link, 0)

void BOTLIB_NAV_SinkExitLinks(void)
{
	se_num = se_tries = se_climbs = se_exits = 0;
	memset(se_state, 0, sizeof(se_state));
	if (!bot_sinkexit || !bot_sinkexit->value || numnodes <= 0 || numnodes > MAX_PNODES)
		return;
	int *comp = malloc(sizeof(int) * numnodes), *size = calloc(numnodes, sizeof(int));
	const int nc = BOTLIB_NAV_ComputeSCC(comp);
	int core = INVALID;
	for (int i = 0; i < numnodes; i++)
		if (comp[i] != INVALID)
			size[comp[i]]++;
	for (int c = 0, best = 0; c < nc; c++)
		if (size[c] > best) { best = size[c]; core = c; }
	memset(se_reach, 0, sizeof(se_reach));
	for (int i = 0; i < numnodes; i++)
		se_reach[i] = core != INVALID && comp[i] == core;
	for (qboolean more = true; more; )
	{
		more = false;
		for (int i = 0; i < numnodes; i++)
		{
			if (se_reach[i] || !nodes[i].inuse)
				continue;
			for (int l = 0; l < nodes[i].num_links; l++)
			{
				const int t = nodes[i].links[l].targetNode;
				if (t >= 0 && t < numnodes && se_reach[t] && nodes[i].links[l].targetNodeType != NODE_POI_LOOKAT)
				{
					se_reach[i] = 1;
					more = true;
					break;
				}
			}
		}
	}
	int sinks = 0;
	for (int i = 0; i < numnodes && se_num < SINKEXIT_MAX; i++)
	{
		if (!nodes[i].inuse || se_reach[i] || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_WATER || nodes[i].type == NODE_POI_LOOKAT)
			continue;
		sinks++;
		int best = INVALID;
		float bd = SINKEXIT_XY;
		for (int r = 0; r < numnodes; r++)
		{
			if (!nodes[r].inuse || nodes[r].type != NODE_LADDER || comp[r] != core)
				continue;
			// at or above the ledge: a rung below it sends the bot down the ladder, and the step off the lip is a fall more often than a grab
			const float dz = nodes[r].origin[2] - nodes[i].origin[2], d = VectorDistanceXY(nodes[i].origin, nodes[r].origin);
			if (dz < 0.f || dz > 48.f || d > bd + 1.f || (d > bd - 1.f && best != INVALID && dz >= nodes[best].origin[2] - nodes[i].origin[2]))
				continue;
			trace_t tr = gi.trace(nodes[i].origin, tv(-16, -16, -6), tv(16, 16, 32), nodes[r].origin, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
			if (tr.startsolid || VectorDistance(tr.endpos, nodes[r].origin) > 24.f)
				continue;
			best = r;
			bd = d;
		}
		if (best == INVALID || !BOTLIB_AddNodeLink(i, best, NODE_LADDER, true))
			continue;
		se_from[se_num] = i;
		se_to[se_num++] = best;
		Com_Printf("%s %s: sink node %d [%.0f %.0f %.0f] -> rung %d [%.0f %.0f %.0f] %.0f u\n", __func__, level.mapname, i, nodes[i].origin[0], nodes[i].origin[1],
			nodes[i].origin[2], best, nodes[best].origin[0], nodes[best].origin[1], nodes[best].origin[2], bd);
	}
	Com_Printf("%s %s: %d sink nodes (of %d, core %d), %d rung links\n", __func__, level.mapname, sinks, numnodes, core != INVALID ? size[core] : 0, se_num);
	free(comp);
	free(size);
}

int BOTLIB_NAV_SinkExitCounts(int *tries, int *climbs, int *exits)
{
	*tries = se_tries;
	*climbs = se_climbs;
	*exits = se_exits;
	return se_num;
}

qboolean BOTLIB_NAV_SinkExitIsLink(int from, int to)
{
	for (int k = 0; k < se_num; k++)
		if (se_from[k] == from && se_to[k] == to)
			return true;
	return false;
}

// Counters: a try is a bot on an added link, a climb that bot on the ladder, an exit that bot back on a node that reaches the core
void BOTLIB_NAV_SinkExitTick(edict_t *self)
{
	const int ei = (int)(self - g_edicts);
	bot_t *b = &self->bot;
	if (!se_num || ei < 0 || ei >= MAX_EDICTS)
		return;
	if (!IS_ALIVE(self))
	{
		se_state[ei] = 0;
		return;
	}
	const char *ev = NULL;
	if (!se_state[ei])
	{
		for (int k = 0; k < se_num; k++)
			if (b->current_node == se_from[k] && b->next_node == se_to[k])
			{
				se_state[ei] = 1;
				se_link[ei] = k;
				se_tries++;
				ev = "try";
				break;
			}
	}
	else if (se_state[ei] == 1 && OnLadder(self))
	{
		se_state[ei] = 2;
		se_climbs++;
		ev = "climb";
	}
	else if (self->groundentity && !OnLadder(self) && b->current_node >= 0 && b->current_node < numnodes && nodes[b->current_node].type != NODE_LADDER &&
		se_reach[b->current_node] && VectorDistance(self->s.origin, nodes[b->current_node].origin) < 64.f)
	{
		se_state[ei] = 0;
		se_exits++;
		ev = "exit";
	}
	if (ev)
		gi.dprintf("%s SINKEXIT %s at [%.0f %.0f %.0f] link %d->%d node %d; %d tries %d climbs %d exits\n", self->client->pers.netname, ev,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], se_from[se_link[ei]], se_to[se_link[ei]], b->current_node, se_tries, se_climbs, se_exits);
}

//rekkie -- Dijkstra pathing -- s
// Currently if path_randomization is enabled and the bot fails to path to its target,
// BOTLIB_DijkstraPath() is run again with path_randomization turned off
// ---------------------------------------------------------------------------
// Binary min-heap for Dijkstra (lazy deletion: stale entries are skipped)
// ---------------------------------------------------------------------------
#define DIJK_HEAP_MAX (MAX_PNODES * 8)
static float dijk_heap_key[DIJK_HEAP_MAX];
static int   dijk_heap_node[DIJK_HEAP_MAX];
static int   dijk_heap_size;
static float nav_floor = -99999.f;

void BOTLIB_NAV_SetFloor(float z)
{
	nav_floor = z;
}

static float nav_hard_cost;	// BOTLIB_NAV_SetHardCost: added to each hard link while set
static float nav_hard_drop;	// BOTLIB_NAV_SetHardDrop: > 0, a link losing more height than this is hard whatever its type
static float nav_ladder_extra;	// BOTLIB_NAV_SetLadderCost (bot_still 1): added to each ladder link while set

// A link the movement code often fails or falls on: jumps, drops, ladders, water (in a test: lane routes added 2 stuck events in 3 on jump links)
static float nav_small_drop;	// BOTLIB_NAV_SetSmallDrop: > 0, a stand or crouch drop losing less height than this is not hard
static qboolean nav_small_walk;	// ... and only when a walk off it from its node gets to the other (nav_drop_walk)

// bot_countdown 262144 (with 65536): a walk in 16 u steps from a straight toward b, up steps, falling where the floor ends, reaches b. Small
// stand drops a bot cannot walk off (a lip, a rail, the landing beside a wall) stood bots at their top: tokyo 1871 -> 1578 (32 u), hazel
// 19 -> 1752 (40 u). Kept a map, by link
#define NAV_SW_N 4096
static struct { int key; signed char ok; } nav_sw[NAV_SW_N];
static char nav_sw_map[MAX_QPATH];
static qboolean nav_drop_walk(int from, int to)
{
	if (strcmp(nav_sw_map, level.mapname))
	{
		memset(nav_sw, 0, sizeof(nav_sw));
		Q_strlcpy(nav_sw_map, level.mapname, sizeof(nav_sw_map));
	}
	const int key = from * 65536 + to + 1;
	unsigned h = (unsigned)key * 2654435761u;
	int slot = -1;
	for (int k = 0; k < 16; k++)
	{
		const int i = (int)((h + (unsigned)k) % NAV_SW_N);
		if (nav_sw[i].key == key)
			return nav_sw[i].ok > 0;
		if (!nav_sw[i].key)
		{
			slot = i;
			break;
		}
	}
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	const float *a = nodes[from].origin, *b = nodes[to].origin;
	vec3_t pos, dir;
	VectorCopy(a, pos);
	VectorSubtract(b, a, dir);
	dir[2] = 0;
	qboolean ok = true;
	if (VectorNormalize(dir) >= 1.f)
	{
		int why = 0;
		for (int g = 0; g < 48 && VectorDistanceXY(pos, (float *)b) > 20.f && !why; g++)
		{
			vec3_t next, dn;
			VectorMA(pos, 16.f, dir, next);
			trace_t tr = gi.trace(pos, (float *)mins, (float *)maxs, next, NULL, MASK_PLAYERSOLID);
			if (tr.startsolid || tr.allsolid)
				why = 1;
			else if (tr.fraction < 1.f)
			{
				vec3_t up, upn;
				VectorCopy(pos, up);
				up[2] += STEPSIZE;
				VectorCopy(next, upn);
				upn[2] += STEPSIZE;
				tr = gi.trace(up, (float *)mins, (float *)maxs, upn, NULL, MASK_PLAYERSOLID);
				if (tr.fraction < 1.f || tr.startsolid)
					why = 2;
				VectorCopy(upn, next);
			}
			if (why)
				break;
			VectorCopy(next, dn);
			dn[2] -= 128.f;
			tr = gi.trace(next, (float *)mins, (float *)maxs, dn, NULL, MASK_PLAYERSOLID);
			if (tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f || (gi.pointcontents(tr.endpos) & MASK_WATER))
				why = 3;
			else if (tr.endpos[2] < b[2] - STEPSIZE - 8.f)
				why = 4;
			VectorCopy(tr.endpos, pos);
		}
		ok = !why && VectorDistanceXY(pos, (float *)b) <= 24.f && fabsf(pos[2] - b[2]) <= STEPSIZE + 8.f;
		if (!ok && bot_debug && bot_debug->value)
			gi.dprintf("BOTNAV small drop %d -> %d (%.0f u) not walked off: %s at %.0f %.0f %.0f\n", from, to, a[2] - b[2],
				why == 1 ? "inside" : why == 2 ? "blocked" : why == 3 ? "no floor" : why == 4 ? "below" : "off the node", pos[0], pos[1], pos[2]);
	}
	if (slot >= 0)
	{
		nav_sw[slot].key = key;
		nav_sw[slot].ok = ok ? 1 : -1;
	}
	return ok;
}

qboolean BOTLIB_NAV_LinkHard(int from, int to, int type)
{
	if (nav_small_drop > 0.f && (type == NODE_STAND_DROP || type == NODE_CROUCH_DROP) && from >= 0 && from < numnodes && to >= 0 && to < numnodes &&
		nodes[to].type != NODE_LADDER && nodes[to].type != NODE_WATER && nodes[from].type != NODE_WATER && nodes[from].origin[2] - nodes[to].origin[2] < nav_small_drop &&
		(!nav_small_walk || nav_drop_walk(from, to)))
		return false;
	if (type == NODE_JUMPPAD || type == NODE_LADDER || type == NODE_WATER || type == NODE_BOXJUMP || type == NODE_JUMP || type == NODE_STAND_DROP ||
		type == NODE_CROUCH_DROP || type == NODE_UNSAFE_DROP || type == NODE_LADDER_UP || type == NODE_LADDER_DOWN)
		return true;
	if (to >= 0 && to < numnodes && (nodes[to].type == NODE_LADDER || nodes[to].type == NODE_WATER))
		return true;
	if (nav_hard_drop > 0.f && to >= 0 && to < numnodes && from >= 0 && from < numnodes && nodes[from].origin[2] - nodes[to].origin[2] > nav_hard_drop)
		return true;
	return from >= 0 && from < numnodes && nodes[from].type == NODE_WATER;
}

void BOTLIB_NAV_SetHardCost(float cost)
{
	nav_hard_cost = cost;
}

void BOTLIB_NAV_SetLadderCost(float cost)
{
	nav_ladder_extra = cost;
}

// bot_react 64: links into nodes near these places (live mates, their route ends) cost more, up to 1 + k times at the place
#define NAV_MATES_MAX 16
static int nav_mate_n;
static vec3_t nav_mate_pos[NAV_MATES_MAX];
static float nav_mate_k, nav_mate_r;

void BOTLIB_NAV_SetMateCost(int n, const vec3_t *pos, float k, float r)
{
	nav_mate_n = n < NAV_MATES_MAX ? n : NAV_MATES_MAX;
	for (int i = 0; i < nav_mate_n; i++)
		VectorCopy(pos[i], nav_mate_pos[i]);
	nav_mate_k = k;
	nav_mate_r = r;
}

static float nav_mate_mul(int t)
{
	float m = nav_mate_r;
	for (int i = 0; i < nav_mate_n; i++)
	{
		const float dx = nodes[t].origin[0] - nav_mate_pos[i][0], dy = nodes[t].origin[1] - nav_mate_pos[i][1], dz = nodes[t].origin[2] - nav_mate_pos[i][2];
		if (dz > 128.f || dz < -128.f)
			continue;
		const float d = sqrtf(dx * dx + dy * dy);
		m = d < m ? d : m;
	}
	return 1.f + nav_mate_k * (1.f - m / nav_mate_r);
}

void BOTLIB_NAV_SetSmallDrop(float drop, qboolean walk)
{
	nav_small_drop = drop;
	nav_small_walk = walk;
}

void BOTLIB_NAV_SetHardDrop(float drop)
{
	nav_hard_drop = drop;
}

// bot_countdown: P_FallingDamage waives every fall while LIGHTS-CAMERA-ACTION or the spawn shield lasts, and people use that
// (human pickups on wfall: a third of player-rounds take a drop that would hurt after ACTION, landing a median 0.5 s before it;
// bots on the live settings: none). Seconds of that left for this bot; 0 when the cvar is off. StartRound comes on the tick LCA reaches 1.
float BOTLIB_CountdownFreeS(const edict_t *self)
{
	if (!bot_countdown || !bot_countdown->value || !self || !self->client || !self->is_bot || self->deadflag != DEAD_NO || DMFLAGS(DF_NO_FALLING))
		return 0.f;
	const int lca = teamplay->value && lights_camera_action > 0 ? lights_camera_action - 1 : 0;
	const int left = lca > self->client->uvTime ? lca : self->client->uvTime;
	return left > 0 ? left * 0.1f : 0.f;
}

static unsigned long cd_waived, cd_refused, cd_routes;	// links priced free and refused in searches, routes that took one
static unsigned long cd_replans, cd_replan_fail;	// bit 4: routes with a people's drop ahead at the end of the free falls
static byte cd_link[MAX_PNODES];	// the search reached this node by a drop priced free

// A drop from->to (a drop or walk link that loses more than two steps of height) the bot reaches secs_to_from seconds from now, lands
// before the free falls end, and leaves again: not into water, slime or lava, and onto the largest dry strongly connected part
qboolean BOTLIB_NAV_CountdownDrop(float free_s, int from, int to, int type, float secs_to_from)
{
	if (free_s <= 0.f || from < 0 || to < 0 || from >= numnodes || to >= numnodes)
		return false;
	if (type != NODE_STAND_DROP && type != NODE_CROUCH_DROP && type != NODE_UNSAFE_DROP && type != NODE_MOVE && type != NODE_STEP && type != NODE_CROUCH)
		return false;
	if (nodes[from].type == NODE_LADDER || nodes[to].type == NODE_LADDER || nodes[from].type == NODE_WATER)
		return false;
	const float fall = nodes[from].origin[2] - nodes[to].origin[2];
	if (fall <= STEPSIZE * 2)
		return false;
	const float g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f;
	const float t = secs_to_from + VectorDistanceXY(nodes[from].origin, nodes[to].origin) / CD_SPEED + sqrtf(2.f * fall / g);
	if (t + CD_MARGIN > free_s)
	{
		cd_refused++;
		return false;
	}
	vec3_t feet;
	VectorCopy(nodes[to].origin, feet);
	feet[2] -= 16.f;
	if (nodes[to].type == NODE_WATER || !BOTLIB_NAV_InDryCore(to) || (gi.pointcontents(nodes[to].origin) & MASK_WATER) || (gi.pointcontents(feet) & MASK_WATER))
	{
		cd_refused++;
		return false;
	}
	cd_waived++;
	return true;
}

// bot_countdown 4: drop links where people drop in the countdown, <bot_model_dir>/<map>.cddrop (tools:
// cd_drops.py; lines "x0 y0 z0 x1 y1 z1 share": takeoff and landing, player origins). The nav has few drops of 190 u+ (wfall 16 links,
// rok and urban2 none of 260 u+) where people on wfall take one in a third of their countdowns. A link joins the node at the takeoff
// to the node at the landing when a walk off the edge at 300 u/s lands on that floor with a clear walk on; Dijkstra uses it only
// while it is a free drop (BOTLIB_NAV_CountdownDrop), never after ACTION.
#define CD_LINKS_MAX 256
static int cd_from[CD_LINKS_MAX], cd_to[CD_LINKS_MAX], cd_nlinks;
static float cd_share[CD_LINKS_MAX];	// share of people's player-rounds that took this drop
static float cd_total;					// people's countdown drops per player-round on the map ("# total" in the file)

// bot_countdown 8: how much to scale the linked drops' shares so that they add up to people's rate on the map (at most 4x)
float BOTLIB_NAV_CountdownDrawScale(void)
{
	float sum = 0.f;
	for (int i = 0; i < cd_nlinks; i++)
		sum += cd_share[i];
	if (sum <= 0.f || cd_total <= sum)
		return 1.f;
	return cd_total / sum < 4.f ? cd_total / sum : 4.f;
}

int BOTLIB_NAV_CountdownLinkGet(int i, int *from, int *to, float *share)
{
	if (i < 0 || i >= cd_nlinks)
		return 0;
	*from = cd_from[i];
	*to = cd_to[i];
	*share = cd_share[i];
	return cd_nlinks;
}
static byte cd_has[MAX_PNODES];

qboolean BOTLIB_NAV_CountdownLink(int from, int to)
{
	if (from < 0 || from >= numnodes || !cd_has[from])
		return false;
	for (int i = 0; i < cd_nlinks; i++)
		if (cd_from[i] == from && cd_to[i] == to)
			return true;
	return false;
}

// the nearest node within r (xy) whose height is p's plus lo..hi, in sight of p
static int cd_near_node(vec3_t p, float r, float lo, float hi)
{
	int best = INVALID;
	float bd = r;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_WATER || nodes[i].type == NODE_POI_LOOKAT ||
			nodes[i].origin[2] - p[2] < lo || nodes[i].origin[2] - p[2] > hi)
			continue;
		const float d = VectorDistanceXY(nodes[i].origin, p);
		if (d >= bd)
			continue;
		trace_t tr = gi.trace(p, NULL, NULL, nodes[i].origin, NULL, MASK_PLAYERSOLID);
		if (tr.fraction < 1.f)
			continue;
		best = i;
		bd = d;
	}
	return best;
}

void BOTLIB_NAV_CountdownLinks(void)
{
	cd_nlinks = 0;
	cd_total = 0.f;
	memset(cd_has, 0, sizeof(cd_has));
	if (!bot_countdown || !((int)bot_countdown->value & 4) || !bot_model_dir || !bot_model_dir->string[0] || numnodes <= 0)
		return;
	char path[MAX_QPATH * 4];
	Q_snprintf(path, sizeof(path), "%s/%s.cddrop", bot_model_dir->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
	{
		Com_Printf("%s %s: no %s\n", __func__, level.mapname, path);
		return;
	}
	static const vec3_t mins = { -15, -15, -16 }, maxs = { 15, 15, 24 };
	char line[256];
	int lines = 0, nonode = 0, noedge = 0, far = 0, blocked = 0, dup = 0;
	while (fgets(line, sizeof(line), f) && cd_nlinks < CD_LINKS_MAX)
	{
		vec3_t a, l;
		float share;
		if (sscanf(line, "# total %f", &share) == 1)
			cd_total = share;
		if (line[0] == '#' || sscanf(line, "%f %f %f %f %f %f %f", &a[0], &a[1], &a[2], &l[0], &l[1], &l[2], &share) != 7)
			continue;
		lines++;
		// the top of the drop is often a jump's apex, 40-50 u over the floor the jump left
		const int from = cd_near_node(a, 160.f, -96.f, 24.f), to = cd_near_node(l, 128.f, -48.f, 48.f);
		if (from == INVALID || to == INVALID || from == to || nodes[from].origin[2] - nodes[to].origin[2] <= STEPSIZE * 2)
		{
			nonode++;
			int nn = INVALID;
			float nd = 1e9f;
			for (int i = 0; i < numnodes; i++)
				if (nodes[i].inuse && fabsf(nodes[i].origin[2] - (from == INVALID ? a[2] : l[2])) < 160.f &&
					VectorDistanceXY(nodes[i].origin, from == INVALID ? a : l) < nd)
				{
					nd = VectorDistanceXY(nodes[i].origin, from == INVALID ? a : l);
					nn = i;
				}
			Com_Printf("%s %s: drop [%.0f %.0f %.0f] -> [%.0f %.0f %.0f]: no node pair (takeoff %d, landing %d; nearest node to the missing end %d at %.0f u, z %.0f)\n",
				__func__, level.mapname, a[0], a[1], a[2], l[0], l[1], l[2], from, to, nn, nd, nn != INVALID ? nodes[nn].origin[2] : 0.f);
			continue;
		}
		// walk from the takeoff node toward the landing until the floor is gone
		vec3_t dir, prev, e;
		VectorSubtract(l, nodes[from].origin, dir);
		dir[2] = 0;
		const float len = VectorNormalize(dir);
		VectorCopy(nodes[from].origin, prev);
		qboolean edge = false, wall = false;
		for (float s = 16.f; s <= len && s <= 768.f; s += 16.f)
		{
			VectorMA(nodes[from].origin, s, dir, e);
			trace_t tr = gi.trace(prev, (float *)mins, (float *)maxs, e, NULL, MASK_PLAYERSOLID);
			if (tr.fraction < 1.f || tr.startsolid)
			{
				wall = true;
				break;
			}
			vec3_t down = { e[0], e[1], e[2] - 48.f };
			tr = gi.trace(e, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID);
			if (tr.fraction >= 1.f)
			{
				edge = true;
				break;
			}
			VectorCopy(e, prev);
		}
		if (wall || !edge)
		{
			noedge++;
			Com_Printf("%s %s: drop [%.0f %.0f %.0f] -> [%.0f %.0f %.0f]: %s from node %d\n", __func__, level.mapname, a[0], a[1], a[2], l[0], l[1], l[2],
				wall ? "a wall on the way to the edge" : "no edge", from);
			continue;
		}
		// a walk off the edge at 300 u/s lands short of a jump's landing: the short landing must be the same floor, with a clear walk on
		const float fall = nodes[from].origin[2] - nodes[to].origin[2];
		const float g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f;
		const float air = VectorDistanceXY(e, nodes[to].origin), reach = 0.9f * 300.f * sqrtf(2.f * fall / g);
		vec3_t over, land;
		VectorSubtract(nodes[to].origin, e, dir);
		dir[2] = 0;
		VectorNormalize(dir);
		VectorMA(e, air < reach ? air : reach, dir, over);
		over[2] = e[2];
		trace_t t1 = gi.trace(e, (float *)mins, (float *)maxs, over, NULL, MASK_PLAYERSOLID);
		vec3_t down = { over[0], over[1], nodes[to].origin[2] - 64.f };
		trace_t t2 = gi.trace(over, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID);
		VectorCopy(t2.endpos, land);
		trace_t t3 = gi.trace(land, (float *)mins, (float *)maxs, nodes[to].origin, NULL, MASK_PLAYERSOLID);
		const qboolean shortfall = air > reach + 16.f;
		if (t1.fraction < 1.f || t1.startsolid || t2.startsolid || t2.fraction >= 1.f || fabsf(land[2] - nodes[to].origin[2]) > 48.f ||
			(shortfall && (t3.fraction < 1.f || air - reach > 320.f)) || (gi.pointcontents(land) & MASK_WATER) || (gi.pointcontents(nodes[to].origin) & MASK_WATER))
		{
			if (shortfall)
				far++;
			else
				blocked++;
			Com_Printf("%s %s: drop [%.0f %.0f %.0f] -> [%.0f %.0f %.0f]: %s (air %.0f, walk-off reach %.0f, lands at z %.0f)\n", __func__, level.mapname,
				a[0], a[1], a[2], l[0], l[1], l[2], shortfall ? "a walk-off lands short and not on that floor" : "blocked", air, reach, land[2]);
			continue;
		}
		if (!BOTLIB_AddNodeLink(from, to, fall > NODE_MAX_FALL_HEIGHT ? NODE_CROUCH_DROP : NODE_STAND_DROP, true))
		{
			dup++;
			continue;
		}
		cd_from[cd_nlinks] = from;
		cd_share[cd_nlinks] = share;
		cd_to[cd_nlinks++] = to;
		cd_has[from] = 1;
		Com_Printf("%s %s: node %d [%.0f %.0f %.0f] -> %d [%.0f %.0f %.0f] drop %.0f, %.1f%% of countdowns\n", __func__, level.mapname, from,
			nodes[from].origin[0], nodes[from].origin[1], nodes[from].origin[2], to, nodes[to].origin[0], nodes[to].origin[1], nodes[to].origin[2], fall, share * 100.f);
	}
	fclose(f);
	Com_Printf("%s %s: %d drops read, %d links added; no nodes %d, no edge %d, too far %d, blocked %d, link there already %d\n", __func__,
		level.mapname, lines, cd_nlinks, nonode, noedge, far, blocked, dup);
}

// bot_countdown 4: once falls cost health again, a route that still has one of people's countdown drops ahead is planned afresh (the
// search no longer takes those links); when there is no other way the old route stays and the fall guard holds the bot at the edge
void BOTLIB_NAV_CountdownTick(edict_t *self)
{
	static int retry[MAX_EDICTS];
	bot_t *b = &self->bot;
	const int ei = (int)(self - g_edicts);
	if (!cd_nlinks || !self->groundentity || b->state != BOT_MOVE_STATE_MOVE || b->goal_node == INVALID || b->goal_node >= numnodes ||
		b->current_node == INVALID || b->current_node >= numnodes || level.framenum < retry[ei] || BOTLIB_CountdownFreeS(self) > 0.f)
		return;
	const int end = b->node_list_count < MAX_NODELIST ? b->node_list_count : MAX_NODELIST;
	qboolean ahead = BOTLIB_NAV_CountdownLink(b->current_node, b->next_node);
	for (int i = b->node_list_current > 0 ? b->node_list_current : 0, prev = b->current_node; i < end && !ahead; i++)
	{
		const int n = b->node_list[i];
		if (n == INVALID || n < 0 || n >= numnodes)
			break;
		ahead = BOTLIB_NAV_CountdownLink(prev, n);
		prev = n;
	}
	if (!ahead)
		return;
	const int goal = b->goal_node;
	b->node_list_count = 0;
	const qboolean ok = BOTLIB_DijkstraPath(self, b->current_node, goal, false);
	if (ok)
		b->goal_node = goal;
	else
		retry[ei] = level.framenum + HZ;
	cd_replans++;
	if (!ok)
		cd_replan_fail++;
}

void BOTLIB_NAV_CountdownPrint(void)
{
	static int next;
	static char map[64];
	if (!bot_countdown || !bot_countdown->value)
		return;
	if (strcmp(map, level.mapname))
	{
		Q_strlcpy(map, level.mapname, sizeof(map));
		cd_waived = cd_refused = cd_routes = cd_replans = cd_replan_fail = 0;
		next = level.framenum + 60 * HZ;
		int over[3] = { 0, 0, 0 };
		for (int a = 0; a < numnodes; a++)
			for (int l = 0; l < nodes[a].num_links; l++)
			{
				const int t = nodes[a].links[l].targetNode;
				const float fall = t >= 0 && t < numnodes ? nodes[a].origin[2] - nodes[t].origin[2] : 0.f;
				over[0] += fall > 190.f;
				over[1] += fall > 260.f;
				over[2] += fall > 360.f;
			}
		gi.dprintf("BOTCD map %s: links dropping more than 190 u %d, 260 u %d, 360 u %d\n", level.mapname, over[0], over[1], over[2]);
	}
	if (level.framenum < next)
		return;
	gi.dprintf("BOTCD map %s value %g: drop links priced free %lu, too late or no way on %lu (search expansions), routes taking one %lu; people's drop links %d, routes replanned at the end %lu (no other way %lu)\n", level.mapname, bot_countdown->value, cd_waived, cd_refused, cd_routes,
		cd_nlinks, cd_replans, cd_replan_fail);
	BOTLIB_ModelCountdownPrint();
	next = level.framenum + 60 * HZ;
}

static void dijk_heap_push(float key, int node)
{
	if (dijk_heap_size >= DIJK_HEAP_MAX)
		return; // pathological; the search just gets a little less optimal
	int i = dijk_heap_size++;
	while (i > 0)
	{
		int parent = (i - 1) >> 1;
		if (dijk_heap_key[parent] <= key)
			break;
		dijk_heap_key[i] = dijk_heap_key[parent];
		dijk_heap_node[i] = dijk_heap_node[parent];
		i = parent;
	}
	dijk_heap_key[i] = key;
	dijk_heap_node[i] = node;
}

static int dijk_heap_pop(float *key)
{
	int node = dijk_heap_node[0];
	*key = dijk_heap_key[0];
	dijk_heap_size--;
	if (dijk_heap_size > 0)
	{
		float k = dijk_heap_key[dijk_heap_size];
		int n = dijk_heap_node[dijk_heap_size];
		int i = 0;
		while (1)
		{
			int l = 2 * i + 1, r = l + 1, m = i;
			float mk = k;
			if (l < dijk_heap_size && dijk_heap_key[l] < mk) { m = l; mk = dijk_heap_key[l]; }
			if (r < dijk_heap_size && dijk_heap_key[r] < mk) { m = r; }
			if (m == i)
				break;
			dijk_heap_key[i] = dijk_heap_key[m];
			dijk_heap_node[i] = dijk_heap_node[m];
			i = m;
		}
		dijk_heap_key[i] = k;
		dijk_heap_node[i] = n;
	}
	return node;
}

// ---------------------------------------------------------------------------
// BOTLIB_DijkstraPath -- shortest path over node links (proper Dijkstra).
//
// The previous implementation was a greedy walk that gave up whenever it met
// an unvisited node of infinite weight; measured on wfall it failed 93-99% of
// requests, including goals a few hundred units away. This version:
//   * is a real Dijkstra with a binary heap (correct and fast on 8k nodes),
//   * keeps the output contract: ent->pathList holds the nodes after 'from'
//     through 'to', ent->bot.node_list/node_list_count/current_node/next_node
//     are filled, node_random_path is noted, and the per-node popularity
//     weight tweak on busy nodes is preserved,
//   * expresses path_randomization as a per-link cost jitter plus the
//     popularity penalty, so bots taking "random" routes still get valid ones.
// ---------------------------------------------------------------------------
// bot_tele_why: what the last search's links cost and which it refused, and how the way it found compares with others it knew
static float wl_part[MAX_PNODES][WAY_PARTS];
static struct { int from, to; const char *why; } wl_no[128];
static int wl_no_n, wl_on[MAX_PNODES], wl_stamp;

static void wl_refuse(int from, int to, const char *why)
{
	if (wl_no_n < (int)q_countof(wl_no))
	{
		wl_no[wl_no_n].from = from;
		wl_no[wl_no_n].to = to;
		wl_no[wl_no_n++].why = why;
	}
}

static void wl_way(edict_t *ent, int from, int to)
{
	static short way[MAX_PNODES];
	static float sum[MAX_PNODES][WAY_PARTS];
	bot_way_t w = { .to = to, .n = 1 };
	int n = 0;

	for (int k = to; k != from && k != INVALID && n < MAX_PNODES - 1; k = nodefrom[k])
		way[n++] = k;
	way[n++] = from;
	for (int i = 0; i < n / 2; i++)
	{
		const short t = way[i];
		way[i] = way[n - 1 - i];
		way[n - 1 - i] = t;
	}
	if (++wl_stamp > 30000)
	{
		memset(wl_on, 0, sizeof(wl_on));
		wl_stamp = 1;
	}
	memset(sum[0], 0, sizeof(sum[0]));
	for (int i = 0; i < n; i++)
	{
		wl_on[way[i]] = wl_stamp * 65536 + i;
		for (int p = 0; i && p < WAY_PARTS; p++)
			sum[i][p] = sum[i - 1][p] + wl_part[way[i]][p];
	}
	w.cost[0] = nodeweight[to];
	memcpy(w.part[0], sum[n - 1], sizeof(w.part[0]));

	// a side way leaves the way taken at one of its nodes and joins it again by a plain link; the search has its price up to there
	#define WL_IDX(k) (wl_on[k] / 65536 == wl_stamp ? wl_on[k] % 65536 : -1)
	for (int i = 1; i < n; i++)
	{
		const int t = way[i];
		for (int l = 0; l < nodes[t].num_links; l++)
		{
			const int m = nodes[t].links[l].targetNode;
			if (m < 0 || m >= numnodes || !nodeused[m] || WL_IDX(m) >= 0)
				continue;
			float c = -1.f;
			for (int k = 0; k < nodes[m].num_links; k++)
				if (nodes[m].links[k].targetNode == t && nodes[m].links[k].targetNodeType == NODE_MOVE)
					c = fmaxf(nodes[m].links[k].cost, VectorDistance(nodes[m].origin, nodes[t].origin));
			const float cost = nodeweight[to] + nodeweight[m] + c - nodeweight[t];
			if (c < 0.f || cost < w.cost[0] || (w.n == 3 && cost >= w.cost[2]))
				continue;
			int a = m;
			while (WL_IDX(a) < 0 && nodefrom[a] != a && nodefrom[a] != INVALID)
				a = nodefrom[a];
			const int ai = WL_IDX(a);
			if (ai < 0 || ai >= i || nodeweight[m] - nodeweight[a] < 300.f)
				continue;
			int mid = m;
			while (mid != a && nodeweight[mid] > 0.5f * (nodeweight[m] + nodeweight[a]))
				mid = nodefrom[mid];
			qboolean apart = mid != a;
			for (int k = 0; k < n && apart; k++)
				apart = VectorDistance(nodes[mid].origin, nodes[way[k]].origin) >= 150.f;
			if (!apart)
				continue;
			int at = w.n < 3 ? w.n : 2;
			for (int k = 1; k < w.n; k++)
				if (VectorDistance(nodes[mid].origin, nodes[w.mid[k]].origin) < 200.f)
					at = cost < w.cost[k] ? k : 0;
			if (!at)
				continue;
			w.cost[at] = cost;
			w.meet[at] = t;
			w.mid[at] = mid;
			for (int p = 0; p < WAY_PARTS; p++)
				w.part[at][p] = sum[ai][p] + sum[n - 1][p] - sum[i][p];
			for (int k = m; k != a; k = nodefrom[k])
				for (int p = 0; p < WAY_PARTS; p++)
					w.part[at][p] += wl_part[k][p];
			w.part[at][WAY_LEN] += c;
			if (at == w.n)
				w.n++;
			if (w.n == 3 && w.cost[2] < w.cost[1])
			{
				const bot_way_t o = w;
				for (int k = 1; k < 3; k++)
				{
					w.cost[k] = o.cost[3 - k];
					w.meet[k] = o.meet[3 - k];
					w.mid[k] = o.mid[3 - k];
					memcpy(w.part[k], o.part[3 - k], sizeof(w.part[k]));
				}
			}
		}
	}
	for (int i = 0; i < wl_no_n && w.n_no < 3; i++)
	{
		const int at = WL_IDX(wl_no[i].from), next = WL_IDX(wl_no[i].to);
		if (at < 0 || next == at + 1 || (next >= 0 && next < at))
			continue;
		w.no_from[w.n_no] = wl_no[i].from;
		w.no_to[w.n_no] = wl_no[i].to;
		w.no_why[w.n_no++] = wl_no[i].why;
	}
	#undef WL_IDX
	BOTLIB_DLogWay(ent, &w);
}

qboolean BOTLIB_DijkstraPath(edict_t* ent, int from, int to, qboolean path_randomization)
{
	const qboolean wl = bot_tele_why->value != 0.f;
	float wp[WAY_PARTS];
	if (from == INVALID || to == INVALID || from >= numnodes || to >= numnodes)
	{
		gi.dprintf("%s: invalid nodes from %i to %i\n", __func__, from, to);
		return false;
	}

	AntInitSearch(ent); // Clears nodeused/nodefrom and the bot's pathList
	BOTLIB_LadderRouteBegin(ent);	// bot_lad 1
	for (int i = 0; i < numnodes; i++)
		nodeweight[i] = NAV_INFINITE;
	// bot_countdown 1: seconds of free falls left, and how far the bot is from the search's start (a route extension starts at a goal)
	const float cd_free = ((int)bot_countdown->value & 1) ? BOTLIB_CountdownFreeS(ent) : 0.f;
	const float cd_t0 = cd_free > 0.f ? VectorDistance(ent->s.origin, nodes[from].origin) / CD_SPEED : 0.f;
	const float gj_t0 = VectorDistance(ent->s.origin, nodes[from].origin) / CD_SPEED;	// a "timed" .gapj
	if (cd_free > 0.f)
		memset(cd_link, 0, sizeof(cd_link[0]) * numnodes);

	wl_no_n = 0;
	dijk_heap_size = 0;
	nodeweight[from] = 0;
	nodefrom[from] = from;
	dijk_heap_push(0, from);

	while (dijk_heap_size > 0)
	{
		float key;
		int n = dijk_heap_pop(&key);
		if (nodeused[n] || key > nodeweight[n])
			continue; // stale heap entry
		nodeused[n] = true;
		bot_pick_count.expansions++;
		if (n == to)
			break;

		for (int i = 0; i < nodes[n].num_links; i++)
		{
			int t = nodes[n].links[i].targetNode;
			if (t == INVALID || t >= numnodes || nodeused[t])
				continue;
			if (nodes[n].links[i].targetNodeType == NODE_POI_LOOKAT) // not a real link
				continue;
			if (nodes[t].origin[2] < nav_floor)
				continue;

			float cost = nodes[n].links[i].cost;
			if (cost < 1.0f)
				cost = VectorDistance(nodes[n].origin, nodes[t].origin);
			if (cost < 1.0f)
				cost = 1.0f;

			// bot_countdown 1: a drop that lands while falls are free is a plain run (the baked costs of human links carry a fall surcharge too)
			const qboolean cd_drop = cd_free > 0.f && nodes[n].origin[2] - nodes[t].origin[2] > STEPSIZE * 2 &&
				BOTLIB_NAV_CountdownDrop(cd_free, n, t, nodes[n].links[i].targetNodeType, cd_t0 + nodeweight[n] / CD_SPEED);
			if (cd_drop)
				cost = VectorDistance(nodes[n].origin, nodes[t].origin);
			else if (cd_has[n] && BOTLIB_NAV_CountdownLink(n, t))
				continue;	// bot_countdown 4: people's countdown drops are free drops or nothing
			// bot_pdrop 1: people's drops carry their own price (length + damage bound), or are closed to a bot without the health
			if (!cd_drop && BOTLIB_PDropShut(ent, n, t))
			{
				DLOG(wl_refuse(n, t, "shut"));
				continue;
			}
			const float pdc = !cd_drop ? BOTLIB_PDropCost(ent, n, t) : -1.f;
			if (pdc == -2.f)
			{
				DLOG(wl_refuse(n, t, BOTLIB_PDropNo()));
				continue;
			}
			const float gjc = pdc < 0.f ? BOTLIB_GapCost(ent, n, t, gj_t0 + nodeweight[n] / CD_SPEED) : -1.f;	// bot_gapj 4
			if (gjc == -2.f)
			{
				DLOG(wl_refuse(n, t, BOTLIB_GapNo()));
				continue;
			}
			const qboolean pd_link = pdc >= 0.f || gjc >= 0.f;
			if (pd_link)
				cost = pdc >= 0.f ? pdc : gjc;
			if (wl)
			{
				memset(wp, 0, sizeof(wp));
				wp[WAY_LEN] = fminf(cost, fmaxf(VectorDistance(nodes[n].origin, nodes[t].origin), 1.f));
				wp[pdc >= 0.f ? WAY_FALL : WAY_LINK] = cost - wp[WAY_LEN];
				wp[WAY_OTHER] = cost;
			}
			#define WL_PART(p) do { if (wl) { wp[p] += cost - wp[WAY_OTHER]; wp[WAY_OTHER] = cost; } } while (0)
			// Priced at path time (the baked costs predate it): a drop that costs health is the last
			// resort, climbs are not dearer than the time they take
			if (BOTLIB_MoveTune() && !cd_drop && !pd_link)
			{
				int lt = nodes[n].links[i].targetNodeType;
				if (lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP || lt == NODE_UNSAFE_DROP)
				{
					float fall = nodes[n].origin[2] - nodes[t].origin[2];
					if (fall > 231.0f) // standing drops hurt from about 231 u of origin height (10 hp), +4 hp per 5 u
						cost += 300.0f + 45.0f * (0.8f * fall - 185.0f > 10.0f ? 0.8f * fall - 185.0f : 10.0f);
					WL_PART(WAY_FALL);
				}
				else if (lt == NODE_LADDER)
					cost *= 0.75f;
				else if (lt == NODE_JUMP && nodes[t].origin[2] > nodes[n].origin[2] + STEPSIZE)
					cost -= 24.0f;
				if (cost < 1.0f)
					cost = 1.0f;
			}
			WL_PART(WAY_LINK);
			// bot_route 32: on a route that prices hard links, any link that comes down far enough to hurt (drops, and jump links
			// off ledges: rok 591->789, 304 u, 50 hp) is the last resort
			if (nav_hard_cost > 0.f && !cd_drop && !pd_link)
			{
				const int lt3 = nodes[n].links[i].targetNodeType;
				if (lt3 != NODE_LADDER && lt3 != NODE_LADDER_UP && lt3 != NODE_LADDER_DOWN && lt3 != NODE_WATER && nodes[t].type != NODE_WATER)
					cost += BOTLIB_RouteHurtCost(nodes[n].origin[2] - nodes[t].origin[2]);
			}
			WL_PART(WAY_FALL);
			if (nav_hard_cost > 0.f && !cd_drop && !pd_link && BOTLIB_NAV_LinkHard(n, t, nodes[n].links[i].targetNodeType))
			{
				if (!BOTLIB_JumpLinkProven(n, t))
					cost += nav_hard_cost;
				else if (ent)
				{
					// bot_countdown 8192: a proven hop is waived for lanes, less so for a bot whose player hops less than most (people repeat
					// their hop rate: split-half Spearman 0.79), so the roster does not all take the stairs alike
					const float hd = BOTLIB_ModelHopDial(ent);
					if (hd < 1.f)
						cost += nav_hard_cost * 2.f * (1.f - hd);
				}
			}

			WL_PART(WAY_HARD);
			if (nav_ladder_extra > 0.f)
			{
				const int lt4 = nodes[n].links[i].targetNodeType;
				if (lt4 == NODE_LADDER || lt4 == NODE_LADDER_UP || lt4 == NODE_LADDER_DOWN || nodes[t].type == NODE_LADDER)
					cost += nav_ladder_extra;
			}
			cost += BOTLIB_LadderLinkExtra(n, t, nodes[n].links[i].targetNodeType);
			cost += BOTLIB_PDropLadderExtra(ent, n, t);	// bot_pdrop 32
			if (cost < 1.0f)
				cost = 1.0f;
			WL_PART(WAY_LADDER);
			if (nav_mate_n > 0 && t != to)
			{
				// bot_fallspeed 16: the mate price must not make a drop that hurts the cheaper way round a mate
				// (cloud2 1221->172, 252 u: 3 falls in 216 base matches, 6 in 54 with bot_react 64)
				const int lt2 = nodes[n].links[i].targetNodeType;
				if ((BOTLIB_FallSpeedBits() & 16) && (lt2 == NODE_STAND_DROP || lt2 == NODE_CROUCH_DROP || lt2 == NODE_UNSAFE_DROP) &&
					nodes[n].origin[2] - nodes[t].origin[2] > 231.0f)
					cost *= 1.f + nav_mate_k;
				else
					cost *= nav_mate_mul(t);
			}

			WL_PART(WAY_MATE);
			// Busy-node popularity penalty (keeps bots from all taking one corridor)
			if (nodes[t].num_links > 3 && nodes[t].weight > 0)
				cost *= 1.0f + nodes[t].weight;
			WL_PART(WAY_BUSY);
			if (ent && BOTLIB_LadderStallBlocked(ent, n, t))
			{
				DLOG(wl_refuse(n, t, "ladder-stall"));
				continue;
			}
			if (ent && BOTLIB_ClimbNotForTeam(ent, n, t))
			{
				DLOG(wl_refuse(n, t, "not-his-team"));
				continue;
			}
			// This bot just failed to make progress along this link
			if (ent && (BOTLIB_LinkAvoided(ent, n, t) || BOTLIB_JumpUpAvoided(ent, n, t)))
			{
				cost *= BOTLIB_LadderStallAvoided(ent, n, t) ? 1000.0f : 30.0f;
				DLOG(wl_refuse(n, t, "just-failed"));
			}
			WL_PART(WAY_AVOID);
			// Random routes: jitter link costs instead of skipping links
			if (path_randomization && t != to)
				cost *= 1.0f + random() * 0.6f;

			float nw = nodeweight[n] + cost;
			if (nw < nodeweight[t])
			{
				nodeweight[t] = nw;
				nodefrom[t] = n;
				if (wl)
				{
					wp[WAY_OTHER] = cost - wp[WAY_OTHER];
					memcpy(wl_part[t], wp, sizeof(wp));
				}
				if (cd_free > 0.f)
					cd_link[t] = cd_drop;
				dijk_heap_push(nw, t);
			}
		}
	}

	if (!nodeused[to] || to == from)
		return false; // unreachable

	if (cd_free > 0.f)
		for (int k = to; k != from && k != INVALID; k = nodefrom[k])
			if (cd_link[k])
			{
				cd_routes++;
				break;
			}

	#undef WL_PART
	if (wl && ent && ent->client)
		wl_way(ent, from, to);

	// Reconstruct: pathList = nodes after 'from' ... 'to'
	int newNode = to;
	SLLpush_front(&ent->pathList, newNode);
	while ((newNode = nodefrom[newNode]) != INVALID && newNode != from)
	{
		if (nodes[newNode].num_links > 3)
		{
			nodes[newNode].weight += 0.1;
			if (nodes[newNode].weight > 0.5) // Limit max weight
				nodes[newNode].weight = 0; // Reset back to normal weight
			if (nodes[newNode].weight < 0) // Sanity check
				nodes[newNode].weight = 0;
		}
		SLLpush_front(&ent->pathList, newNode);
	}

	ent->bot.node_list_count = BOTLIB_SLL_Query_All_Nodes(ent, &ent->pathList, ent->bot.node_list, MAX_NODELIST);
	ent->bot.node_list_current = 0;
	if (ent->bot.node_list_count)
	{
		ent->bot.current_node = from;
		ent->bot.next_node = ent->bot.node_list[0];
	}
	ent->bot.node_random_path = path_randomization;

	if (SLLempty(&ent->pathList))
		return false;
	BOTLIB_LadderRouteDone(ent, from, to);
	return true;
}

// Many refinements planned
//
qboolean	AntFindPath(edict_t* ent, int from, int to)
{
	int counter = 0; // Link array counter
	//int link_counter = 0; // Link counter
	int	newNode = INVALID; // Stores the node being tested
	int atNode; // Structures for search
	botlib_sll_t	openList; // Locally declared OPEN list
	openList.head = openList.tail = NULL; // MUST do this!!

	// Safety first again - we don't want crashes!
	if (from == INVALID || to == INVALID)
		return false;

	// Put startnode on the OPEN list
	atNode = from;
	nodefrom[atNode] = INVALID;
	SLLpush_back(&openList, from);
	nodeused[from] = true;

	//Com_Printf("%s NEW PATH [%d to %d]\n", __func__, from, to);


	// While there are nodes on the OPEN list AND we are not at destNode
	while (!SLLempty(&openList) && newNode != to)
	{
		// Where we are
		atNode = SLLfront(&openList);

		//Com_Printf("%s atNode [%d]\n", __func__, atNode);

		// Safety check
		if (atNode <= INVALID)
			return false;


		// Get random start point (instead of always starting at 0)
		int start_point = 0; 
		//if (nodes[atNode].num_links) // If we have links
		//	start_point = rand() % (nodes[atNode].num_links); // start at random link
		//if (start_point + 1 > MAXLINKS)
		//	start_point = 0;

		//int start_point = 0;
		counter = start_point;

		// Go to next link, check for unused node
		//while (++counter != start_point)
		while (counter != nodes[atNode].num_links)
		{
			/*
			if (counter + 1 > MAXLINKS) //MAXLINKS
			{
				counter = 0;
				if (counter == start_point)
					break;
			}
			*/

			if (nodes[atNode].links[counter].targetNodeType == NODE_POI_LOOKAT) // POI look at nodes are not real links
				continue;

			// Using an array for FAST access to the path rather than a CLOSED list
			newNode = nodes[atNode].links[counter].targetNode; // Get next linked node

			//Com_Printf("%s counter[%d] newNode [%d]\n", __func__, counter, newNode);
			counter++;

			if (newNode == INVALID)
				continue;
			else
			{
				/*
				// Check for failure rates on links
				// If the fail rate is > 0, then we have a chance of skipping the node
				// The higher the targetFailures, the higher the chance of skipping
				//Com_Printf("%s %s: n[%d] l[%d] f[%d]\n", __func__, ent->client->pers.netname, newNode, counter, nodes[atNode].links[counter].targetFailures);
				if (nodes[atNode].links[counter].targetFailures > 1)
				{
					float percent = (1 / nodes[atNode].links[counter].targetFailures);
					if (random() < percent)
					{
						//Com_Printf("%s %s: Skipping node %d due to %d failures\n", __func__, ent->client->pers.netname, newNode, nodes[atNode].links[counter].targetFailures);
						continue;
					}
				}
				*/

				if (0)
				{
					// [1] Less expensive
					// Randomize paths
					//if (random() < 0.1) // how often we skip a targetNode
					//	continue;

					// [2] Expensive
					// Try to occasionally break up paths, expensive operation
					//if (random() < 0.01)
					{
						// Check if node is free, otherwise check next link
						if (Botlib_Nav_NodeInUse(ent, newNode) == false)
							if (random() < 0.1)
								continue;
					}
				}

				//if (nodes[atNode].links[counter].targetNodeType == NODE_LADDER_UP || nodes[atNode].links[counter].targetNodeType == NODE_LADDER_DOWN)
				//	continue;

				// If newNode NOT on open or closed list
				if (!nodeused[newNode])
				{
					nodeused[newNode] = true; // Mark node as used
					nodefrom[newNode] = atNode; // Add to OPEN list
					SLLpush_back(&openList, newNode); // Store it
				}

				if (newNode == to) // If node being linked is destNode then quit
					break;
			}
		}

		SLLpop_front(&openList); // Remove atNode from the OPEN List
	}



	/*
	// While there are nodes on the OPEN list AND we are not at destNode
	while (!SLLempty(&openList) && newNode != to)
	{
		counter = 0;

		// Where we are
		atNode = SLLfront(&openList);

		////Com_Printf("%s atNode [%d]\n", __func__, atNode);

		// Safety check
		if (atNode <= INVALID)
			return false;

		// Using an array for FAST access to the path rather than a CLOSED list
		newNode = nodes[atNode].links[counter].targetNode;

		// Process this node putting linked nodes on the OPEN list
		while (newNode != INVALID)
		{
			////Com_Printf("%s newNode [%d]\n", __func__, newNode);

			// If newNode NOT on open or closed list
			if (!nodeused[newNode])
			{
				nodeused[newNode] = true; // Mark node as used
				nodefrom[newNode] = atNode; // Add to OPEN list
				SLLpush_back(&openList, newNode); // Store it
			}
			
			if (newNode == to) // If node being linked is destNode then quit
				break;

			// Go to next link, check for unused node
			while (++counter < MAXLINKS)
			{
				newNode = nodes[atNode].links[counter].targetNode; // Get next linked node

				if(newNode == INVALID)
					break;

				// [1] Less expensive
				// Randomize paths
				if (nodes[atNode].links[counter].targetNodeType == NODE_LADDER_UP || nodes[atNode].links[counter].targetNodeType == NODE_LADDER_DOWN)
					break;
				if (random() < 0.25) // how often we skip a targetNode
					continue;
				else
					break;

				// [2] Expensive
				// Try to occasionally break up paths, expensive operation
				//if (random() < 0.88)
				//{
				//	// Check if node is free, otherwise check next link
				//	if (Botlib_Nav_NodeInUse(ent, newNode) == false)
				//		break;
				//}
				//else
				//	break;

			}
			if (counter >= MAXLINKS || newNode == INVALID)
				break;

			//if (++counter >= MAXLINKS) // Increase counter and check we're in bounds
			//	break;
			//newNode = nodes[atNode].links[counter].targetNode; // Get next linked node
		}
		
		SLLpop_front(&openList); // Remove atNode from the OPEN List
	}
	*/

	// Free up the memory we allocated
	SLLdelete(&openList);

	//Com_Printf("%s PATH newNode [%d] to [%d]\n", __func__, newNode, to);

	// Optimise stored path with this new information
	if (newNode == to)
	{
		// Make the path using the fromnode array pushing node numbers on in reverse order
		// so we can SLLpop_front them back later
		SLLpush_front(&ent->pathList, newNode);

		//rekkie -- DEV_1 -- s
		// This happens when a bot dies and respawns, nodefrom[to] spits out INVALID
		// Check if INVALID to avoid accessing [-1] array
		if (nodefrom[to] != INVALID)
		//rekkie -- DEV_1 -- e
			path_table[nodefrom[to]][to] = to; // Set the to path in node array because this is shortest path

		//Com_Printf("%s path_table[ nodefrom[%d][%d] = %d\n", __func__, to, to, to);
		//int prev_newNode = newNode;

		// We earlier set our start node to INVALID to set up the termination
		// Check if there is a path, and it's not the node we're standing on (safety check)
		while ((newNode = nodefrom[newNode]) != INVALID && (newNode != from))
		{
			//Com_Printf("%s %d = nodefrom[%d]\n", __func__, newNode, prev_newNode);
			//prev_newNode = newNode;

			// Push it onto the pathlist
			SLLpush_front(&ent->pathList, newNode);
			// Set the path in the node array to match this shortest path
			path_table[nodefrom[newNode]][to] = newNode;

			//Com_Printf("%s path_table[ nodefrom[%d] ][ %d ] = %d\n", __func__, newNode, to, newNode);
		}

		//Com_Printf("%s EXIT PATH\n\n", __func__);

		// Each time a path is found, make a copy
		ent->bot.node_list_count = BOTLIB_SLL_Query_All_Nodes(ent, &ent->pathList, ent->bot.node_list, MAX_NODELIST); // Retrieve the nodes in the list
		ent->bot.node_list_current = 0;
		if (ent->bot.node_list_count) // Set the current and next nodes
		{
			ent->bot.current_node = ent->bot.node_list[0];
			ent->bot.next_node = ent->bot.node_list[1];
		}

		if (0)
		{
			if (1)
			{
				Com_Printf("%s s[%d] g[%d] node_list[", __func__, from, to);
				for (int i = 0; i < ent->bot.node_list_count; i++)
				{
					Com_Printf(" %d ", ent->bot.node_list[i]);
				}
				Com_Printf(" ]\n");
			}
			else
				Com_Printf("%s from[%d] to[%d]\n", __func__, from, to);
			//Com_Printf("%s found a path\n", __func__);
		}

		return true;
	}
	// else
	return false;
}

//=============================
// LinkExists
//=============================
//
// Check we haven't wandered off path!
//
qboolean	AntLinkExists(int from, int to)
{
	int counter = 0;
	int	testnode;

	if (from == INVALID || to == INVALID)
		return false;

	// Check if the link exists
	while (counter < MAXLINKS)
	{
		testnode = nodes[from].links[counter].targetNode; // Get next linked node
		if (testnode == to)
		{
			return true; // A path exists from -> to 
		}
		else if (testnode == INVALID)
		{
			return false; // No more links and no path found
		}
		counter++;
	}
	
	return false; // Didn't find it!
}




// Draw the bot path
qboolean BOTLIB_DrawPath(edict_t* self)
{
	//rekkie -- debug drawing -- s
#if DEBUG_DRAWING
	int curr_node, next_node;
	float line_width;
	uint32_t color;
	uint32_t blue = MakeColor(0, 0, 255, 255); // Blue
	uint32_t red = MakeColor(255, 0, 0, 255); // Red
	void (*DrawBox)(int number, vec3_t origin, uint32_t color, vec3_t mins, vec3_t maxs, int time, qboolean occluded) = NULL;
	void (*DrawArrow)(int number, vec3_t start, vec3_t end, const uint32_t color, float line_width, int time, qboolean occluded) = NULL;
	DrawBox = players[0]->client->pers.draw->DrawBox;
	DrawArrow = players[0]->client->pers.draw->DrawArrow;
	players[0]->client->pers.draw->boxes_inuse = true; // Flag as being used
	players[0]->client->pers.draw->arrows_inuse = true; // Flag as being used
	int jumppad_box_num = 0; // Counter to display more than one jumpbox at once
	int start = self->bot.node_list_current - 1;
	if (start < 0)
		start = 0;
	for (int i = start; (i + 1) < self->bot.node_list_count; i++)
	{
		curr_node = self->bot.node_list[i]; // Next node in the list
		next_node = self->bot.node_list[i + 1]; // Next node in the list

		if (curr_node == INVALID || next_node == INVALID)
			break;

		if (players[0]->client->pers.draw->draw_arrow_num + 1 > MAX_DRAW_ARROWS)
			players[0]->client->pers.draw->draw_arrow_num = 0;
		players[0]->client->pers.draw->draw_arrow_num;

		// Draw current link as thicker line
		if (self->bot.current_node == curr_node)
		{
			line_width = 10.0;
			color = MakeColor(255, 255, 0, 255); // Yellow
		}
		else // Draw all other links as thinner lines
		{
			line_width = 1.0;
			color = MakeColor(0, 255, 0, 255); // Green
		}

		// Show jumppad nodes as a blue box
		for (int i = 0; i < nodes[curr_node].num_links; i++)
		{
			if (nodes[curr_node].links[i].targetNode == next_node)
			{
				if (nodes[curr_node].links[i].targetNodeType == NODE_JUMPPAD)
				{
					DrawBox(jumppad_box_num, nodes[curr_node].origin, blue, nodes[curr_node].mins, nodes[curr_node].maxs, 100, false);
					jumppad_box_num++;
				}
				break;
			}
		}

		DrawArrow(players[0]->client->pers.draw->draw_arrow_num, nodes[curr_node].origin, nodes[next_node].origin, color, line_width, 100, false);
		players[0]->client->pers.draw->draw_arrow_num++;
	}

	// Draw goal node
	DrawBox(jumppad_box_num, nodes[self->bot.goal_node].origin, red, nodes[self->bot.goal_node].mins, nodes[self->bot.goal_node].maxs, 100, false);

#endif
	//rekkie -- debug drawing -- e

	return true;
}




//==============================
// SLLpush_front
//==============================
// Add to the front of the list
//
void SLLpush_front(botlib_sll_t* list, int node)
{
	botlib_sll_nodes_t* temp;

	// Store the current head pointer
	temp = list->head;
	// allocate memory for the new data (LEVEL tagged)
	list->head = gi.TagMalloc(sizeof(botlib_sll_nodes_t), TAG_LEVEL);
	// Set up the data and pointer
	list->head->node = node;
	list->head->next = temp;
	// Check if there;'s a next item
	if (!list->head->next)
	{
		// Set the tail pointer = head
		list->tail = list->head;
	}
}

//==============================
// SLLpop_front
//==============================
// Remove the item from the front of the list
//
void SLLpop_front(botlib_sll_t* list)
{
	botlib_sll_nodes_t* temp;

	// Store the head pointer
	temp = list->head;
	// Check if there's a next item
	if (list && list->head)
	{
		if (list->head == list->tail)
		{
			// List is now emptying
			list->tail = list->head = NULL;
		}
		else
		{
			// Move head to point to next item
			list->head = list->head->next;
		}
		// Free the memory (LEVEL tagged)
		gi.TagFree(temp);
	}
	else
	{
		gi.bprintf(PRINT_HIGH, "Attempting to POP an empty list!\n");
	}
}

//rekkie -- DEV_1 -- s
//==============================
// BOTLIB_SLL_Query_Next_Node
//==============================
// Query the SLL for the next node
// Returns the next node, otherwise returns INVALID if next node cannot be found (end of list, or list is NULL)
int BOTLIB_SLL_Query_Next_Node(botlib_sll_t* list)
{
	if (0) //DEBUG: Print out the entire list
	{
		// Check if there's a next item
		if (list && list->head && list->head != list->tail && list->head->next != NULL)
		{
			Com_Printf("%s nodes[ ", __func__);
			Com_Printf("%d ", list->head->node); // Print head node
			botlib_sll_nodes_t* next = list->head->next;
			while (next != NULL)
			{
				if (list->head == list->tail) // We're already at the last item
					break;
				else
				{
					Com_Printf("%d ", next->node); // Print next node
					next = next->next; // Get the next SLL item
				}
			}
			Com_Printf("]\n");
		}
	}

	// Check if there's a next item
	if (list && list->head)
	{
		if (list->head == list->tail || list->head->next == NULL) // We're already at the last item
		{
			return INVALID; // No next item
		}
		else
		{
			botlib_sll_nodes_t* next = list->head->next; // Get the next SLL item
			return next->node; // return the next node
		}
	}

	return INVALID; // Empty list
}
//==============================
// BOTLIB_SLL_Query_All_Nodes
//==============================
// Query the SLL list and return all its nodes
// node_list is the returned list of nodes
// max_nodes is the maximum allowed nodes we can store in node_list
// Returns the node count
int BOTLIB_SLL_Query_All_Nodes(edict_t *ent, botlib_sll_t* list, int* node_list, const int max_nodes)
{
	//int node_count = 0; // Node count

	if (ent->bot.node_list_count + 1 > max_nodes) 
		return ent->bot.node_list_count;

	// Check if there's a next item
	if (list && list->head && list->head != list->tail && list->head->next != NULL)
	{
		//node_list[ent->bot.node_list_count++] = ent->bot.current_node; // Save current node
		node_list[ent->bot.node_list_count++] = list->head->node; // Save head node
		botlib_sll_nodes_t* next = list->head->next;
		while (next != NULL)
		{
			if (ent->bot.node_list_count + 1 > max_nodes) return ent->bot.node_list_count;

			if (list->head == list->tail) // We're already at the last item
				break;
			else
			{
				node_list[ent->bot.node_list_count++] = next->node; // Save next node
				next = next->next; // Get the next SLL item
			}
		}
	}

	return ent->bot.node_list_count; // Return node count
}
//rekkie -- DEV_1 -- e

//==============================
// SLLfront
//==============================
// Get the integer value from the front of the list
// without removing the item (Query the list)
//
int	SLLfront(botlib_sll_t* list)
{
	if (list && !SLLempty(list))
		return(list->head->node);
	else
		return INVALID;
}

//==============================
// SLLpush_front
//==============================
// Add to the back of the list
//
void SLLpush_back(botlib_sll_t* list, int node)
{
	botlib_sll_nodes_t* temp;

	// Allocate memory for the new item (LEVEL tagged)
	temp = (botlib_sll_nodes_t*)gi.TagMalloc(sizeof(botlib_sll_nodes_t), TAG_LEVEL);
	// Store the data
	temp->node = node;
	temp->next = NULL;		// End of the list
	// Store the new item in the list
	// Is the list empty?
	if (!list->head)
	{
		// Yes - add as a new item
		list->head = temp;
		list->tail = temp;
	}
	else
	{
		// No make this the new tail item
		list->tail->next = temp;
		list->tail = temp;
	}
}

//==============================
// SLLempty
//==============================
// See if the list is empty (false if not empty)
//
qboolean SLLempty(botlib_sll_t* list)
{
	// If there is any item in the list then it is NOT empty...
	if (list)
		return (list->head == NULL);
	else	// No list so return empty
		return true;
}

//===============================
// Delete the list
//===============================
// Avoids memory leaks
//
void SLLdelete(botlib_sll_t* list)
{
	botlib_sll_nodes_t* temp;

	while (!SLLempty(list))
	{
		temp = list->head;
		list->head = list->head->next;
		gi.TagFree(temp);
	}
}
