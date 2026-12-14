#include "AppHdr.h"

#include "losglobal.h"

#include "coord.h"
#include "coordit.h"
#include "libutil.h"
#include "los-def.h"
#include "player.h"

#define LOS_KNOWN 4

typedef uint8_t losfield_t;
typedef losfield_t halflos_t[LOS_MAX_RANGE+1][2*LOS_MAX_RANGE+1];
static const int o_half_x = 0;
static const int o_half_y = LOS_MAX_RANGE;
typedef halflos_t globallos_t[GXM][GYM];

static globallos_t globallos;

// Small L1-resident cache dedicated to you.pos() so monster LOS queries never
// evict it. Avoids strided lookups across the ~856 KB globallos table when
// player::see_cell() is queried hundreds of times per turn.
struct los_center_cache
{
    coord_def center = coord_def(-1, -1);
    losfield_t known_mask = 0;
    losfield_t grid[2 * LOS_MAX_RANGE + 1][2 * LOS_MAX_RANGE + 1];
};
static los_center_cache player_los;

static losfield_t* _lookup_globallos(const coord_def& p, const coord_def& q)
{
    COMPILE_CHECK(LOS_KNOWN * 2 <= sizeof(losfield_t) * 8);

    if (!map_bounds(p) || !map_bounds(q))
        return nullptr;
    coord_def diff = q - p;
    if (diff.rdist() > LOS_RADIUS)
        return nullptr;
    // p < q iff p.x < q.x || p.x == q.x && p.y < q.y
    if (diff < coord_def(0, 0))
        return &globallos[q.x][q.y][-diff.x + o_half_x][-diff.y + o_half_y];
    else
        return &globallos[p.x][p.y][ diff.x + o_half_x][ diff.y + o_half_y];
}

static void _save_los(los_def* los, los_type l)
{
    const coord_def o = los->get_center();
    const bool cache_player = (o == you.pos() && map_bounds(o));
    if (cache_player)
    {
        if (player_los.center != o || !player_los.known_mask)
        {
            player_los.center = o;
            player_los.known_mask = 0;
            memset(player_los.grid, 0, sizeof(player_los.grid));
        }
    }
    int y1 = o.y - LOS_MAX_RANGE;
    int y2 = o.y + LOS_MAX_RANGE;
    int x1 = o.x - LOS_MAX_RANGE;
    int x2 = o.x + LOS_MAX_RANGE;
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++)
        {
            if (max(abs(o.x - x), abs(o.y - y)) > LOS_MAX_RANGE)
                continue;

            coord_def ri(x, y);
            losfield_t* flags = _lookup_globallos(o, ri);
            if (!flags)
                continue;
            *flags |= l << LOS_KNOWN;
            if (los->see_cell(ri))
            {
                *flags |= l;
                if (cache_player)
                    player_los.grid[x - o.x + LOS_MAX_RANGE][y - o.y + LOS_MAX_RANGE] |= l;
            }
            else
            {
                *flags &= ~l;
                if (cache_player)
                    player_los.grid[x - o.x + LOS_MAX_RANGE][y - o.y + LOS_MAX_RANGE] &= ~l;
            }
        }
    if (cache_player)
        player_los.known_mask |= l;
}

// Opacity at p has changed.
void invalidate_los_around(const coord_def& p)
{
    int x1 = max(p.x - LOS_MAX_RANGE, 0);
    int y1 = max(p.y - LOS_MAX_RANGE, 0);
    int x2 = min(p.x, GXM - 1);
    int y2 = min(p.y + LOS_MAX_RANGE, GYM - 1);
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++)
            memset(globallos[x][y], 0, sizeof(halflos_t));
    if (player_los.known_mask
        && (p - player_los.center).rdist() <= 2 * LOS_MAX_RANGE)
    {
        player_los.known_mask = 0;
    }
}

void invalidate_los()
{
    memset(globallos, 0, sizeof(globallos));
    player_los.known_mask = 0;
}

static void _update_globallos_at(const coord_def& p, los_type l)
{
    switch (l)
    {
    case LOS_DEFAULT:
        {
            los_def los(p, opc_default);
            los.update();
            _save_los(&los, l);
            break;
        }
    case LOS_NO_TRANS:
        {
            los_def los(p, opc_no_trans);
            los.update();
            _save_los(&los, l);
            break;
        }
    case LOS_SOLID:
        {
            los_def los(p, opc_solid);
            los.update();
            _save_los(&los, l);
            break;
        }
    case LOS_SOLID_SEE:
        {
            los_def los(p, opc_solid_see);
            los.update();
            _save_los(&los, l);
            break;
        }
    default:
        die("invalid opacity");
    }
}

static void _populate_player_los(const coord_def& p, los_type l)
{
    if (player_los.center != p || !player_los.known_mask)
    {
        player_los.center = p;
        player_los.known_mask = 0;
        memset(player_los.grid, 0, sizeof(player_los.grid));
    }

    for (int dy = -LOS_MAX_RANGE; dy <= LOS_MAX_RANGE; ++dy)
        for (int dx = -LOS_MAX_RANGE; dx <= LOS_MAX_RANGE; ++dx)
        {
            const coord_def q(p.x + dx, p.y + dy);
            losfield_t* flags = _lookup_globallos(p, q);
            if (!flags)
                continue;
            if (!(*flags & (l << LOS_KNOWN)))
            {
                // _update_globallos_at -> _save_los populates player_los directly.
                _update_globallos_at(p, l);
                return;
            }
            if (*flags & l)
                player_los.grid[dx + LOS_MAX_RANGE][dy + LOS_MAX_RANGE] |= l;
        }
    player_los.known_mask |= l;
}

bool cell_see_cell(const coord_def& p, const coord_def& q, los_type l)
{
    if (l == LOS_NONE)
        return true;

    if (p == player_los.center && (player_los.known_mask & l))
    {
        if (!map_bounds(q))
            return false;
        const int dx = q.x - p.x;
        const int dy = q.y - p.y;
        if (dx < -LOS_RADIUS || dx > LOS_RADIUS
            || dy < -LOS_RADIUS || dy > LOS_RADIUS)
        {
            return false;
        }
        return (player_los.grid[dx + LOS_MAX_RANGE][dy + LOS_MAX_RANGE] & l) != 0;
    }

    if (p == you.pos() && map_bounds(p))
    {
        _populate_player_los(p, l);
        if (!map_bounds(q))
            return false;
        const int dx = q.x - p.x;
        const int dy = q.y - p.y;
        if (dx < -LOS_RADIUS || dx > LOS_RADIUS
            || dy < -LOS_RADIUS || dy > LOS_RADIUS)
        {
            return false;
        }
        return (player_los.grid[dx + LOS_MAX_RANGE][dy + LOS_MAX_RANGE] & l) != 0;
    }

    losfield_t* flags = _lookup_globallos(p, q);

    if (!flags)
        return false; // outside range

    if (!(*flags & (l << LOS_KNOWN)))
        _update_globallos_at(p, l);

    ASSERT(*flags & (l << LOS_KNOWN));
    return (*flags & l) != 0;
}
