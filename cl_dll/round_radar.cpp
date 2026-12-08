// Round, turning map radar (CS2 style).
// Distributed under the same GPL licence as radar.cpp.
//
// Fair play: an enemy is drawn ONLY if the server has just sent his position
// in a "Radar" message (the spotted_radar AMX Mod X plugin does this when a
// teammate really sees him). Positions the client happens to know are never
// used for enemies, because that would be a wallhack.

#include "hud.h"
#include "cl_util.h"
#include "triangleapi.h"
#include "hud_spectator.h"
#include "com_model.h"
#include "ui/vgui2/cs_vgui2.h"
#include "round_radar.h"

#include <math.h>
#include <string.h>

#ifdef _WIN32
#define RR_IMPORT extern "C" __declspec(dllimport)
#define RR_CALL __stdcall
#else
#define RR_IMPORT extern "C"
#define RR_CALL
#endif
RR_IMPORT void RR_CALL glBegin( unsigned int mode );
RR_IMPORT void RR_CALL glEnd( void );
RR_IMPORT void RR_CALL glVertex2f( float x, float y );
RR_IMPORT void RR_CALL glColor4ub( unsigned char r, unsigned char g, unsigned char b, unsigned char a );
RR_IMPORT void RR_CALL glEnable( unsigned int cap );
RR_IMPORT void RR_CALL glDisable( unsigned int cap );
RR_IMPORT void RR_CALL glBlendFunc( unsigned int src, unsigned int dst );
RR_IMPORT void RR_CALL glPushAttrib( unsigned int mask );
RR_IMPORT void RR_CALL glPopAttrib( void );
#ifdef _WIN32
RR_IMPORT void * RR_CALL wglGetCurrentContext( void );
#endif

namespace
{
const unsigned int RR_POLYGON = 0x0009, RR_TEXTURE_2D = 0x0DE1, RR_BLEND = 0x0BE2;
const unsigned int RR_CULL_FACE = 0x0B44, RR_DEPTH_TEST = 0x0B71, RR_ALPHA_TEST = 0x0BC0;
const unsigned int RR_SRC_ALPHA = 0x0302, RR_ONE_MINUS_SRC_ALPHA = 0x0303;
// current colour + enables + blend func. NOT the texture bits: the engine
// remembers by itself which texture is bound.
const unsigned int RR_SAVE_BITS = 0x0001 | 0x2000 | 0x4000;

const int   CIRCLE_SIDES  = 64;
const int   MAX_POLY      = 4 + CIRCLE_SIDES;
const float SPOTTED_TIME  = 1.0f;   // an enemy dot stays this long (seconds)
const float DEATH_X_TIME  = 6.0f;   // a red X stays this long (seconds)
const float TWO_PI        = 6.2831853f;

struct Colour { int r, g, b; };

// The five team colours: blue, green, yellow, orange, purple
const Colour TEAM_COLOURS[5] =
{
	{ 75, 135, 245 }, { 50, 190, 85 }, { 240, 215, 50 }, { 235, 130, 40 }, { 150, 75, 225 }
};

struct PolyVertex { float x, y, u, v; };
struct DeathMark  { bool active; float until; Vector origin; };

cvar_t *g_round = NULL, *g_range = NULL, *g_size = NULL;
bool  g_zoomedOut = false, g_bigMap = false;
bool  g_wasDead[33];
float g_radarMsgTime[33];
float g_lastDraw = -100.0f;
DeathMark g_marks[33];

// Filled in at the start of every draw
float g_cx, g_cy, g_radius, g_scale, g_cos, g_sin;
Vector g_me;

float ClampF( float v, float lo, float hi ) { return v < lo ? lo : ( v > hi ? hi : v ); }

void Zoom_f( void )       { g_zoomedOut = !g_zoomedOut; }
void BigMapDown_f( void ) { g_bigMap = true; }
void BigMapUp_f( void )   { g_bigMap = false; }

// World position -> screen position. The direction we look at is always "up".
void ToScreen( float wx, float wy, float &sx, float &sy )
{
	const float dx = wx - g_me.x, dy = wy - g_me.y;
	const float ahead = dx * g_cos + dy * g_sin;
	const float right = dx * g_sin - dy * g_cos;
	sx = g_cx + right * g_scale;
	sy = g_cy - ahead * g_scale;
}

// Cuts a polygon so that only the part inside the circle is left.
int ClipToCircle( PolyVertex *poly, int count )
{
	PolyVertex out[MAX_POLY];
	for( int side = 0; side < CIRCLE_SIDES && count >= 3; side++ )
	{
		const float a = TWO_PI * side / CIRCLE_SIDES;
		const float nx = cosf( a ), ny = sinf( a );
		int n = 0;
		for( int i = 0; i < count; i++ )
		{
			const PolyVertex &p = poly[i], &q = poly[( i + 1 ) % count];
			const float dp = ( p.x - g_cx ) * nx + ( p.y - g_cy ) * ny - g_radius;
			const float dq = ( q.x - g_cx ) * nx + ( q.y - g_cy ) * ny - g_radius;
			if( dp <= 0.0f && n < MAX_POLY )
				out[n++] = p;
			if( ( dp < 0.0f && dq > 0.0f ) || ( dp > 0.0f && dq < 0.0f ) )
			{
				const float t = dp / ( dp - dq );
				PolyVertex c = { p.x + ( q.x - p.x ) * t, p.y + ( q.y - p.y ) * t,
					p.u + ( q.u - p.u ) * t, p.v + ( q.v - p.v ) * t };
				if( n < MAX_POLY )
					out[n++] = c;
			}
		}
		memcpy( poly, out, sizeof( PolyVertex ) * n );
		count = n;
	}
	return count;
}

// One square piece of the map picture. (x,y) and (x2,y2) are world corners.
void DrawTile( model_s *map, int frame, float x, float y, float x2, float y2, bool rotated )
{
	// How the picture lies on the piece depends on the "ROTATED" line of the
	// overview .txt file. Same order as CHudSpectator::DrawOverviewLayer.
	PolyVertex p[MAX_POLY];
	memset( p, 0, sizeof( p ) );
	ToScreen( x,  y,  p[0].x, p[0].y );
	ToScreen( x2, y,  p[1].x, p[1].y );
	ToScreen( x2, y2, p[2].x, p[2].y );
	ToScreen( x,  y2, p[3].x, p[3].y );
	p[0].u = 0; p[0].v = 0;
	p[2].u = 1; p[2].v = 1;
	if( rotated ) { p[1].u = 1; p[1].v = 0; p[3].u = 0; p[3].v = 1; }
	else          { p[1].u = 0; p[1].v = 1; p[3].u = 1; p[3].v = 0; }

	const int count = ClipToCircle( p, 4 );
	if( count < 3 || !gEngfuncs.pTriAPI->SpriteTexture( map, frame ) )
		return;

	gEngfuncs.pTriAPI->Begin( TRI_POLYGON );
	for( int i = 0; i < count; i++ )
	{
		gEngfuncs.pTriAPI->TexCoord2f( p[i].u, p[i].v );
		gEngfuncs.pTriAPI->Vertex3f( p[i].x, p[i].y, 0 );
	}
	gEngfuncs.pTriAPI->End();
}

void DrawMap( model_s *map, const overviewInfo_t &info )
{
	int n = (int)sqrt( (double)( map->numframes / 12 ) );
	if( n < 1 )
		return;
	const int across = n * 4, down = n * 3;
	const float wide = 8192.0f / info.zoom;   // long side of the picture, in world units
	const float tall = wide * 0.75f;          // short side
	const float stepAcross = wide / across, stepDown = tall / down;
	const bool rotated = info.rotated != 0;

	int frame = 0;
	for( int row = 0; row < down; row++ )
	{
		for( int col = 0; col < across; col++, frame++ )
		{
			if( rotated )
			{
				const float x = info.origin[0] - wide * 0.5f + col * stepAcross;
				const float y = info.origin[1] + tall * 0.5f - row * stepDown;
				DrawTile( map, frame, x, y, x + stepAcross, y - stepDown, true );
			}
			else
			{
				const float x = info.origin[0] + tall * 0.5f - row * stepDown;
				const float y = info.origin[1] + wide * 0.5f - col * stepAcross;
				DrawTile( map, frame, x, y, x - stepDown, y - stepAcross, false );
			}
		}
	}
}

// ---- simple one-colour shapes ----

void Disc( float x, float y, float radius, const Colour &c, int alpha )
{
	const int sides = radius > 20 ? CIRCLE_SIDES : 20;
	glColor4ub( c.r, c.g, c.b, alpha );
	glBegin( RR_POLYGON );
	for( int i = 0; i < sides; i++ )
	{
		const float a = TWO_PI * i / sides;
		glVertex2f( x + cosf( a ) * radius, y + sinf( a ) * radius );
	}
	glEnd();
}

void Bar( float x, float y, float dx, float dy, float half, const Colour &c )
{
	const float len = sqrtf( dx * dx + dy * dy );
	const float ox = -dy / len * half, oy = dx / len * half;
	glColor4ub( c.r, c.g, c.b, 255 );
	glBegin( RR_POLYGON );
	glVertex2f( x - dx + ox, y - dy + oy );
	glVertex2f( x + dx + ox, y + dy + oy );
	glVertex2f( x + dx - ox, y + dy - oy );
	glVertex2f( x - dx - ox, y - dy - oy );
	glEnd();
}

void Cross( float x, float y, float s, const Colour &c )
{
	const Colour black = { 0, 0, 0 };
	Bar( x, y, s, s, s * 0.5f, black );   Bar( x, y, s, -s, s * 0.5f, black );
	Bar( x, y, s, s, s * 0.25f, c );      Bar( x, y, s, -s, s * 0.25f, c );
}

// A player: coloured dot, plus a small white tip that shows where he looks.
void Dot( float x, float y, float s, const Colour &c, bool hasTip, float tipAngle )
{
	const Colour black = { 0, 0, 0 };
	if( hasTip )
	{
		const float dx = sinf( tipAngle ), dy = -cosf( tipAngle );
		glColor4ub( 255, 255, 255, 255 );
		glBegin( RR_POLYGON );
		glVertex2f( x + dx * s * 2.1f, y + dy * s * 2.1f );
		glVertex2f( x - dy * s * 0.7f, y + dx * s * 0.7f );
		glVertex2f( x + dy * s * 0.7f, y - dx * s * 0.7f );
		glEnd();
	}
	Disc( x, y, s + 1.5f, black, 255 );
	Disc( x, y, s, c, 255 );
}

// World -> screen, but things outside the circle stick to its edge (if "stick")
// or are skipped (returns false).
bool Place( const Vector &w, bool stick, float margin, float &x, float &y )
{
	ToScreen( w.x, w.y, x, y );
	const float dx = x - g_cx, dy = y - g_cy;
	const float dist = sqrtf( dx * dx + dy * dy ), limit = g_radius - margin;
	if( dist <= limit )
		return true;
	if( !stick )
		return false;
	x = g_cx + dx / dist * limit;
	y = g_cy + dy / dist * limit;
	return true;
}

// True if the server is sending us this player right now (smooth position).
bool IsLive( cl_entity_t *ent, cl_entity_t *local )
{
	return ent && local && ent->player &&
		ent->curstate.messagenum >= local->curstate.messagenum;
}

bool RecentlySpotted( int i, float time, float window )
{
	return g_radarMsgTime[i] <= time && time - g_radarMsgTime[i] < window;
}

void UpdateDeaths( float time, int team, int me )
{
	const bool resumed = time < g_lastDraw || time - g_lastDraw > 1.0f;
	g_lastDraw = time;
	for( int i = 1; i <= 32; i++ )
	{
		const bool dead = g_PlayerExtraInfo[i].dead;
		const bool mate = g_PlayerExtraInfo[i].teamnumber == team;
		if( !resumed && dead && !g_wasDead[i] && i != me &&
			( mate || RecentlySpotted( i, time, 2.0f ) ) )
		{
			g_marks[i].active = true;
			g_marks[i].until = time + DEATH_X_TIME;
			g_marks[i].origin = g_PlayerExtraInfo[i].origin;
		}
		if( !dead || time > g_marks[i].until )
			g_marks[i].active = false;
		g_wasDead[i] = dead;
	}
}

void DrawMarkers( float time, int team, int me )
{
	const float s = ClampF( g_radius * 0.035f, 4.0f, 9.0f );
	const Colour red = { 235, 35, 35 };
	cl_entity_t *local = gEngfuncs.GetLocalPlayer();
	float x, y;

	for( int i = 1; i <= 32; i++ )
		if( g_marks[i].active && Place( g_marks[i].origin, false, s, x, y ) )
			Cross( x, y, s, red );

	int colour = 0;
	for( int i = 1; i <= 32; i++ )
	{
		const extra_player_info_t &info = g_PlayerExtraInfo[i];
		if( info.teamnumber != team )
		{
			if( ( info.teamnumber == TEAM_CT || info.teamnumber == TEAM_TERRORIST ) &&
				!info.dead && RecentlySpotted( i, time, SPOTTED_TIME ) &&
				Place( info.origin, true, s, x, y ) )
				Dot( x, y, s, red, false, 0 );
			continue;
		}
		const Colour &c = TEAM_COLOURS[colour++ % 5];
		if( i == me || info.dead )
			continue;

		cl_entity_t *ent = gEngfuncs.GetEntityByIndex( i );
		const bool live = IsLive( ent, local );
		if( live )
			g_PlayerExtraInfo[i].origin = ent->origin;
		if( !Place( info.origin, true, s, x, y ) )
			continue;
		// How far he looks to the right of us
		const float tip = live ? ( gHUD.m_vecAngles.y - ent->angles[1] ) * TWO_PI / 360.0f : 0.0f;
		Dot( x, y, s, c, live, tip );
		if( info.has_c4 )
			Disc( x + s, y - s, s * 0.5f, red, 255 );
	}

	// The bomb on the floor or planted (the server only tells Terrorists)
	const extra_player_info_t &bomb = g_PlayerExtraInfo[33];
	if( team == TEAM_TERRORIST && !bomb.dead && bomb.radarflashes &&
		Place( bomb.origin, true, s, x, y ) )
	{
		const Colour orange = { 255, 90, 20 }, black = { 0, 0, 0 };
		Bar( x, y, s + 1.5f, 0, s + 1.5f, black );
		Bar( x, y, s, 0, s, orange );
	}

	// Us, always in the middle and always looking up
	colour = 0;
	for( int i = 1; i < me; i++ )
		if( g_PlayerExtraInfo[i].teamnumber == team )
			colour++;
	Dot( g_cx, g_cy, s + 1, TEAM_COLOURS[colour % 5], true, 0 );
}
}

void RoundRadar_Init( void )
{
	g_round = CVAR_CREATE( "cl_radar_round", "1", FCVAR_ARCHIVE );          // 1 = on
	g_range = CVAR_CREATE( "cl_radar_round_range", "1100", FCVAR_ARCHIVE ); // how far you see
	g_size  = CVAR_CREATE( "cl_radar_round_size", "0.175", FCVAR_ARCHIVE ); // part of screen height

	gEngfuncs.pfnAddCommand( "radar_zoom", Zoom_f );
	gEngfuncs.pfnAddCommand( "+radar_map", BigMapDown_f );
	gEngfuncs.pfnAddCommand( "-radar_map", BigMapUp_f );
	RoundRadar_Reset();
}

void RoundRadar_Reset( void )
{
	for( int i = 0; i < 33; i++ )
	{
		g_wasDead[i] = true;
		g_radarMsgTime[i] = -100.0f;
		g_marks[i].active = false;
		g_marks[i].until = 0;
	}
	g_lastDraw = -100.0f;
}

void RoundRadar_OnRadarMessage( int player )
{
	if( player >= 1 && player <= 32 )
		g_radarMsgTime[player] = gHUD.m_flTime;
}

bool RoundRadar_Draw( float time, int team, int &rightEdge )
{
	const overviewInfo_t &info = gHUD.m_Spectator.m_OverviewData;
	model_s *map = gHUD.m_Spectator.GetMapSprite();
	const int me = gHUD.m_Scoreboard.m_iPlayerNum;

	if( !g_round || g_round->value == 0.0f || !map || info.layers <= 0 ||
		strcmp( info.map, gEngfuncs.pfnGetLevelName() ) ||
		info.zoom <= 0.0f || !gEngfuncs.pTriAPI || me < 1 || me > 32 )
		return false;
#ifdef _WIN32
	if( !wglGetCurrentContext() )
		return false; // software video mode cannot draw this
#endif

	UpdateDeaths( time, team, me );

	const float cornerRadius = ScreenHeight * ClampF( g_size->value, 0.08f, 0.35f );
	float range = ClampF( g_range->value, 300.0f, 4000.0f );
	const int top = max( 10, (int)( ScreenHeight * 0.01f ) );
	rightEdge = top + (int)( cornerRadius * 2 );

	if( g_bigMap )
	{
		g_radius = ScreenHeight * 0.45f;
		g_cx = ScreenWidth * 0.5f;
		g_cy = ScreenHeight * 0.5f;
		range = 3600.0f;
	}
	else
	{
		g_radius = cornerRadius;
		g_cx = top + g_radius;
		g_cy = top + g_radius;
		if( g_zoomedOut )
			range *= 2.0f;
	}
	g_scale = g_radius / range;
	g_me = gHUD.m_vecOrigin;
	const float yaw = gHUD.m_vecAngles.y * TWO_PI / 360.0f;
	g_cos = cosf( yaw );
	g_sin = sinf( yaw );

	const Colour black = { 0, 0, 0 };
	glPushAttrib( RR_SAVE_BITS );
	glDisable( RR_CULL_FACE );
	glDisable( RR_DEPTH_TEST );

	// 1. dark see-through circle
	glDisable( RR_TEXTURE_2D );
	glDisable( RR_ALPHA_TEST );
	glEnable( RR_BLEND );
	glBlendFunc( RR_SRC_ALPHA, RR_ONE_MINUS_SRC_ALPHA );
	Disc( g_cx, g_cy, g_radius, black, 130 );

	// 2. the map
	glEnable( RR_TEXTURE_2D );
	gEngfuncs.pTriAPI->RenderMode( kRenderTransTexture );
	gEngfuncs.pTriAPI->CullFace( TRI_NONE );
	gEngfuncs.pTriAPI->Color4f( 1.0f, 1.0f, 1.0f, 0.95f );
	DrawMap( map, info );
	gEngfuncs.pTriAPI->CullFace( TRI_FRONT );
	gEngfuncs.pTriAPI->RenderMode( kRenderNormal );

	// 3. the dots
	glDisable( RR_TEXTURE_2D );
	glDisable( RR_CULL_FACE );
	glEnable( RR_BLEND );
	glBlendFunc( RR_SRC_ALPHA, RR_ONE_MINUS_SRC_ALPHA );
	DrawMarkers( time, team, me );
	glPopAttrib();

	// 4. the place name
	const char *place = g_PlayerExtraInfo[me].location;
	cvar_t *show = gEngfuncs.pfnGetCvarPointer( "cl_radar_show_location" );
	if( place[0] && place[0] != '#' && ( !show || show->value > 0.0f ) && !g_bigMap )
	{
		int wide = 0, tall = 0;
		CS16VGUI2_GetHudStringSize( place, &wide, &tall );
		const bool ct = team == TEAM_CT;
		CS16VGUI2_DrawHudString( (int)g_cx - wide / 2, (int)( g_cy + g_radius ) + 5, place,
			ct ? 160 : 255, ct ? 205 : 180, ct ? 255 : 60, 255 );
	}
	return true;
}
