#pragma once
// Round, turning map radar (CS2 style). See round_radar.cpp.

void RoundRadar_Init( void );                 // cvars + commands
void RoundRadar_Reset( void );                // new map / respawn
void RoundRadar_OnRadarMessage( int player ); // server sent this player's position

// Draws the radar. Returns false when this map has no overview picture or the
// radar is off; the caller then draws the old one. rightEdge = its right side.
bool RoundRadar_Draw( float time, int team, int &rightEdge );
