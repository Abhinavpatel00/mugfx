#ifndef KILNVALE_BODY_H
#define KILNVALE_BODY_H

/* Pure C99 SoA volume-preserving deformable-body physics (§3.2a).
 * Shared by the player and all 4 original Kilnvale creature families.
 * Zero heap allocation, zero Vulkan/GLFW includes, zero bitfields/pointers.
 */

#include "../../mu_lib/mu/mu_macros.h"
#include <stdbool.h>
#include <stdint.h>

MU_BEGIN_EXTERN_C

#define KV_BODY_CAP      64u
#define KV_COLLIDER_CAP  32u
#define KV_GAP_CAP       8u

typedef enum KvFamily {
    KV_FAMILY_BELLOWKIN = 0, /* wind-bag moth: airy, soft, bouncy */
    KV_FAMILY_CLINKER   = 1, /* ceramic tortoise: stiff shell, rolls downhill */
    KV_FAMILY_SPOOLIT   = 2, /* ribbon sprite: tall springy coil, agile */
    KV_FAMILY_DEWBELLE  = 3, /* lantern beetle: balanced, sticky/adhesion trait */
    KV_FAMILY_COUNT     = 4
} KvFamily;

typedef enum KvBodyTraitFlags {
    KV_TRAIT_NONE     = 0u,
    KV_TRAIT_ADHESION = 1u << 0, /* stick to walls / ceilings */
    KV_TRAIT_HARDEN   = 1u << 1, /* high stiffness, low max strain */
    KV_TRAIT_WATER    = 1u << 2, /* low stiffness, buoyant */
    KV_TRAIT_GLOW     = 1u << 3  /* emissive only; body unaffected */
} KvBodyTraitFlags;

typedef struct KvFamilyParams {
    float stiffness;   /* base k for tensor spring D'' = -k(D-I) - cD' */
    float damping;     /* base c */
    float max_strain;  /* diagonal clamp around 1.0 (e.g. 0.42 -> [0.58, 1.42]) */
    float friction;    /* Coulomb mu */
    float buoyancy;    /* upward accel multiplier when submerged */
    float rest_radius; /* default radius in meters */
} KvFamilyParams;

/* Infinite half-space plane collider: signed_dist = dot(n, p) - d >= 0 is outside. */
typedef struct KvPlane {
    float n[3];
    float d;
} KvPlane;

/* Squeeze gap along axis_x: two opposing walls separated by `width` inside z/y slab. */
typedef struct KvGap {
    float center[3];
    float half_len_z;
    float half_height_y;
    float width;       /* clear opening along X */
} KvGap;

typedef struct KvBodyControl {
    float move_dir[3]; /* desired crawl/roll direction in world space */
    float stretch[3];  /* optional stretch bias (0..0.3) */
    float hop_impulse; /* applied once if grounded */
    uint8_t wants_hop;
    uint8_t pad[3];
} KvBodyControl;

typedef struct KvBodyPool {
    uint32_t count;
    /* Position and linear velocity (SoA). */
    float px[KV_BODY_CAP], py[KV_BODY_CAP], pz[KV_BODY_CAP];
    float vx[KV_BODY_CAP], vy[KV_BODY_CAP], vz[KV_BODY_CAP];
    /* Previous tick position for render interpolation. */
    float prev_px[KV_BODY_CAP], prev_py[KV_BODY_CAP], prev_pz[KV_BODY_CAP];
    /* Orientation quaternion (x,y,z,w) and angular velocity. */
    float qx[KV_BODY_CAP], qy[KV_BODY_CAP], qz[KV_BODY_CAP], qw[KV_BODY_CAP];
    float wx[KV_BODY_CAP], wy[KV_BODY_CAP], wz[KV_BODY_CAP];
    /* Symmetric 3x3 deformation tensor D (rest = identity) and its velocity D'. */
    float d_xx[KV_BODY_CAP], d_yy[KV_BODY_CAP], d_zz[KV_BODY_CAP];
    float d_xy[KV_BODY_CAP], d_xz[KV_BODY_CAP], d_yz[KV_BODY_CAP];
    float dv_xx[KV_BODY_CAP], dv_yy[KV_BODY_CAP], dv_zz[KV_BODY_CAP];
    float dv_xy[KV_BODY_CAP], dv_xz[KV_BODY_CAP], dv_yz[KV_BODY_CAP];
    /* Contact state. */
    float cnx[KV_BODY_CAP], cny[KV_BODY_CAP], cnz[KV_BODY_CAP];
    float radius[KV_BODY_CAP];
    uint8_t family[KV_BODY_CAP];
    uint8_t grounded[KV_BODY_CAP];
    uint32_t traits[KV_BODY_CAP];
} KvBodyPool;

typedef struct KvWorldColliders {
    KvPlane  planes[KV_COLLIDER_CAP];
    uint32_t plane_count;
    KvGap    gaps[KV_GAP_CAP];
    uint32_t gap_count;
    float    water_y;
    uint8_t  has_water;
    uint8_t  pad[3];
} KvWorldColliders;

extern const KvFamilyParams KV_FAMILY_PARAMS[KV_FAMILY_COUNT];

void     init_bodies(KvBodyPool *pool);
void     init_colliders(KvWorldColliders *col);
bool     add_plane_collider(KvWorldColliders *col, const float normal[3], float d);
bool     add_gap_collider(KvWorldColliders *col, const KvGap *gap);
uint16_t add_body(KvBodyPool *pool, uint8_t family, uint32_t traits,
                  const float pos[3], float radius);
uint32_t num_bodies(const KvBodyPool *pool);

/* Computes det(D) for body `id`. */
float    body_det_d(const KvBodyPool *pool, uint16_t id);
/* Computes total deformation spring energy (kinetic + potential) for body `id`. */
float    body_strain_energy(const KvBodyPool *pool, uint16_t id);
/* Transforms a body-local point by R(q) * D * p_local + p (used by face parts too). */
void     body_transform_local(const KvBodyPool *pool, uint16_t id,
                              const float local[3], float out_world[3]);
/* Steps all active bodies with 2 internal substeps (1/120 s each for a 60 Hz tick). */
void     step_bodies(KvBodyPool *MU_RESTRICT pool,
                     const KvBodyControl *MU_RESTRICT controls,
                     const KvWorldColliders *MU_RESTRICT col,
                     float dt_sec);

MU_END_EXTERN_C

#endif
