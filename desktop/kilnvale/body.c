#include "body.h"
#include "../../mu_lib/mu/mu_math.h"
#include <math.h>

const KvFamilyParams KV_FAMILY_PARAMS[KV_FAMILY_COUNT] = {
    /* stiffness, damping, max_strain, friction, buoyancy, rest_radius */
    { 170.0f, 11.5f, 0.44f, 0.45f, 1.35f, 0.55f }, /* BELLOWKIN */
    { 260.0f, 18.0f, 0.28f, 0.30f, 0.85f, 0.65f }, /* CLINKER   */
    { 205.0f, 12.5f, 0.46f, 0.52f, 1.15f, 0.48f }, /* SPOOLIT   */
    { 195.0f, 14.0f, 0.38f, 0.55f, 1.10f, 0.52f }  /* DEWBELLE  */
};

static const float    KV_GRAVITY_MPS2    = 14.0f;
static const float    KV_AIR_DRAG        = 0.15f;
static const float    KV_ANG_DRAG        = 1.25f;
static const float    KV_HARDEN_K_MUL    = 1.85f;
static const float    KV_HARDEN_MAX_MUL  = 0.45f;
static const float    KV_WATER_K_MUL     = 0.68f;
static const float    KV_WATER_BUOY_ADD  = 0.70f;
static const float    KV_ADHESION_ACCEL  = 18.0f;
static const float    KV_ADHESION_SKIN_M = 0.04f;
static const float    KV_MOVE_ACCEL      = 12.0f;
static const float    KV_CONTACT_REST    = 0.12f;
static const float    KV_SQUASH_COUPLE   = 0.045f;
static const float    KV_DET_MIN         = 0.15f;
static const uint32_t KV_BODY_SUBSTEPS   = 2u;

static float sym3_det(float xx, float yy, float zz, float xy, float xz, float yz) {
    return xx * (yy * zz - yz * yz)
         - xy * (xy * zz - yz * xz)
         + xz * (xy * yz - yy * xz);
}

static void sym3_normalize_det(float *xx, float *yy, float *zz,
                               float *xy, float *xz, float *yz,
                               float min_diag, float max_diag) {
    *xx = mu_clamp(*xx, min_diag, max_diag);
    *yy = mu_clamp(*yy, min_diag, max_diag);
    *zz = mu_clamp(*zz, min_diag, max_diag);
    float max_shear = 0.35f;
    *xy = mu_clamp(*xy, -max_shear, max_shear);
    *xz = mu_clamp(*xz, -max_shear, max_shear);
    *yz = mu_clamp(*yz, -max_shear, max_shear);

    float det = sym3_det(*xx, *yy, *zz, *xy, *xz, *yz);
    if (det < KV_DET_MIN) {
        /* Shear drove det near zero; attenuate off-diagonals cleanly before scaling. */
        *xy *= 0.5f;
        *xz *= 0.5f;
        *yz *= 0.5f;
        det = sym3_det(*xx, *yy, *zz, *xy, *xz, *yz);
        if (det < KV_DET_MIN) {
            *xy = 0.0f;
            *xz = 0.0f;
            *yz = 0.0f;
            det = (*xx) * (*yy) * (*zz);
        }
    }
    float s = cbrtf(1.0f / (det > 1e-5f ? det : 1.0f));
    *xx *= s;
    *yy *= s;
    *zz *= s;
    *xy *= s;
    *xz *= s;
    *yz *= s;
}

static void effective_params(uint8_t family, uint32_t traits, float radius,
                             float *out_k, float *out_c, float *out_max_strain,
                             float *out_mu, float *out_buoy) {
    uint32_t fi = (family < KV_FAMILY_COUNT) ? (uint32_t)family : 0u;
    const KvFamilyParams *fp = &KV_FAMILY_PARAMS[fi];
    /* Larger bodies wobble slower and stiffer mass ratio damps slightly higher. */
    float size_scale = fp->rest_radius / (radius > 0.15f ? radius : 0.15f);
    float k = fp->stiffness * size_scale;
    float c = fp->damping * sqrtf(size_scale);
    float ms = fp->max_strain;
    float buoy = fp->buoyancy;

    if ((traits & KV_TRAIT_HARDEN) != 0u) {
        k *= KV_HARDEN_K_MUL;
        ms *= KV_HARDEN_MAX_MUL;
    }
    if ((traits & KV_TRAIT_WATER) != 0u) {
        k *= KV_WATER_K_MUL;
        buoy += KV_WATER_BUOY_ADD;
    }
    *out_k = k;
    *out_c = c;
    *out_max_strain = ms;
    *out_mu = fp->friction;
    *out_buoy = buoy;
}

void init_bodies(KvBodyPool *pool) {
    MU_ASSERT(pool != NULL);
    pool->count = 0u;
}

void init_colliders(KvWorldColliders *col) {
    MU_ASSERT(col != NULL);
    col->plane_count = 0u;
    col->gap_count = 0u;
    col->water_y = -1000.0f;
    col->has_water = 0u;
}

bool add_plane_collider(KvWorldColliders *col, const float normal[3], float d) {
    MU_ASSERT(col != NULL && normal != NULL);
    if (col->plane_count >= KV_COLLIDER_CAP) return false;
    KvPlane *p = &col->planes[col->plane_count++];
    mu_vec3_normalize(p->n, normal);
    p->d = d;
    return true;
}

bool add_gap_collider(KvWorldColliders *col, const KvGap *gap) {
    MU_ASSERT(col != NULL && gap != NULL);
    if (col->gap_count >= KV_GAP_CAP) return false;
    col->gaps[col->gap_count++] = *gap;
    return true;
}

uint16_t add_body(KvBodyPool *pool, uint8_t family, uint32_t traits,
                  const float pos[3], float radius) {
    MU_ASSERT(pool != NULL && pos != NULL);
    MU_ASSERT(pool->count < KV_BODY_CAP);
    uint16_t id = (uint16_t)pool->count++;
    float r = radius > 0.0f ? radius : KV_FAMILY_PARAMS[family % KV_FAMILY_COUNT].rest_radius;

    pool->px[id] = pos[0]; pool->py[id] = pos[1]; pool->pz[id] = pos[2];
    pool->prev_px[id] = pos[0]; pool->prev_py[id] = pos[1]; pool->prev_pz[id] = pos[2];
    pool->vx[id] = 0.0f; pool->vy[id] = 0.0f; pool->vz[id] = 0.0f;
    pool->qx[id] = 0.0f; pool->qy[id] = 0.0f; pool->qz[id] = 0.0f; pool->qw[id] = 1.0f;
    pool->wx[id] = 0.0f; pool->wy[id] = 0.0f; pool->wz[id] = 0.0f;
    pool->d_xx[id] = 1.0f; pool->d_yy[id] = 1.0f; pool->d_zz[id] = 1.0f;
    pool->d_xy[id] = 0.0f; pool->d_xz[id] = 0.0f; pool->d_yz[id] = 0.0f;
    pool->dv_xx[id] = 0.0f; pool->dv_yy[id] = 0.0f; pool->dv_zz[id] = 0.0f;
    pool->dv_xy[id] = 0.0f; pool->dv_xz[id] = 0.0f; pool->dv_yz[id] = 0.0f;
    pool->cnx[id] = 0.0f; pool->cny[id] = 1.0f; pool->cnz[id] = 0.0f;
    pool->radius[id] = r;
    pool->family[id] = (uint8_t)(family % KV_FAMILY_COUNT);
    pool->grounded[id] = 0u;
    pool->traits[id] = traits;
    return id;
}

uint32_t num_bodies(const KvBodyPool *pool) {
    MU_ASSERT(pool != NULL);
    return pool->count;
}

float body_det_d(const KvBodyPool *pool, uint16_t id) {
    MU_ASSERT(pool != NULL && id < pool->count);
    return sym3_det(pool->d_xx[id], pool->d_yy[id], pool->d_zz[id],
                    pool->d_xy[id], pool->d_xz[id], pool->d_yz[id]);
}

float body_strain_energy(const KvBodyPool *pool, uint16_t id) {
    MU_ASSERT(pool != NULL && id < pool->count);
    float k, c, ms, mu, buoy;
    effective_params(pool->family[id], pool->traits[id], pool->radius[id],
                     &k, &c, &ms, &mu, &buoy);
    float e_x = pool->d_xx[id] - 1.0f;
    float e_y = pool->d_yy[id] - 1.0f;
    float e_z = pool->d_zz[id] - 1.0f;
    float pot = 0.5f * k * (e_x * e_x + e_y * e_y + e_z * e_z
              + 2.0f * (pool->d_xy[id] * pool->d_xy[id]
                      + pool->d_xz[id] * pool->d_xz[id]
                      + pool->d_yz[id] * pool->d_yz[id]));
    float kin = 0.5f * (pool->dv_xx[id] * pool->dv_xx[id]
                      + pool->dv_yy[id] * pool->dv_yy[id]
                      + pool->dv_zz[id] * pool->dv_zz[id]
              + 2.0f * (pool->dv_xy[id] * pool->dv_xy[id]
                      + pool->dv_xz[id] * pool->dv_xz[id]
                      + pool->dv_yz[id] * pool->dv_yz[id]));
    return pot + kin;
}

void body_transform_local(const KvBodyPool *pool, uint16_t id,
                          const float local[3], float out_world[3]) {
    MU_ASSERT(pool != NULL && local != NULL && out_world != NULL && id < pool->count);
    float d[3];
    d[0] = pool->d_xx[id] * local[0] + pool->d_xy[id] * local[1] + pool->d_xz[id] * local[2];
    d[1] = pool->d_xy[id] * local[0] + pool->d_yy[id] * local[1] + pool->d_yz[id] * local[2];
    d[2] = pool->d_xz[id] * local[0] + pool->d_yz[id] * local[1] + pool->d_zz[id] * local[2];
    float q[4] = { pool->qx[id], pool->qy[id], pool->qz[id], pool->qw[id] };
    float rot[3];
    mu_quat_rotate_vec3(rot, q, d);
    out_world[0] = rot[0] + pool->px[id];
    out_world[1] = rot[1] + pool->py[id];
    out_world[2] = rot[2] + pool->pz[id];
}

static void integrate_quat(float *qx, float *qy, float *qz, float *qw,
                           float wx, float wy, float wz, float dt) {
    float dq_x = 0.5f * (wx * (*qw) + wy * (*qz) - wz * (*qy));
    float dq_y = 0.5f * (wy * (*qw) + wz * (*qx) - wx * (*qz));
    float dq_z = 0.5f * (wz * (*qw) + wx * (*qy) - wy * (*qx));
    float dq_w = 0.5f * (-wx * (*qx) - wy * (*qy) - wz * (*qz));
    float nx = *qx + dq_x * dt;
    float ny = *qy + dq_y * dt;
    float nz = *qz + dq_z * dt;
    float nw = *qw + dq_w * dt;
    float inv = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz + nw * nw + 1e-12f);
    *qx = nx * inv;
    *qy = ny * inv;
    *qz = nz * inv;
    *qw = nw * inv;
}

static void apply_contact_squash(KvBodyPool *pool, uint32_t i,
                                 const float n[3], float vn_imp, float ms) {
    float s = mu_clamp(vn_imp * KV_SQUASH_COUPLE, 0.0f, ms * 0.85f);
    if (s <= 1e-5f) return;
    /* Compress along contact normal n, redistribute volume equally across tangent axes. */
    float nxx = n[0] * n[0], nyy = n[1] * n[1], nzz = n[2] * n[2];
    pool->d_xx[i] += s * (0.5f - 1.5f * nxx);
    pool->d_yy[i] += s * (0.5f - 1.5f * nyy);
    pool->d_zz[i] += s * (0.5f - 1.5f * nzz);
    pool->dv_xx[i] -= s * 8.0f * (nxx - 0.3333f);
    pool->dv_yy[i] -= s * 8.0f * (nyy - 0.3333f);
    pool->dv_zz[i] -= s * 8.0f * (nzz - 0.3333f);
}

static void step_body_substep(KvBodyPool *MU_RESTRICT pool,
                              const KvBodyControl *MU_RESTRICT controls,
                              const KvWorldColliders *MU_RESTRICT col,
                              float h) {
    uint32_t n = pool->count;
    for (uint32_t i = 0; i < n; ++i) {
        float k, c, ms, mu, buoy;
        effective_params(pool->family[i], pool->traits[i], pool->radius[i],
                         &k, &c, &ms, &mu, &buoy);
        float min_diag = 1.0f - ms;
        float max_diag = 1.0f + ms;
        float r = pool->radius[i];

        /* 1. Forces: gravity, buoyancy, adhesion, locomotion. */
        float ay = -KV_GRAVITY_MPS2;
        if (col->has_water && pool->py[i] - r < col->water_y) {
            float sub = mu_clamp((col->water_y - (pool->py[i] - r)) / (2.0f * r), 0.0f, 1.0f);
            ay += KV_GRAVITY_MPS2 * buoy * sub;
        }
        float ax = 0.0f, az = 0.0f;
        if (pool->grounded[i] && (pool->traits[i] & KV_TRAIT_ADHESION) != 0u) {
            /* Pull body gently toward its active contact surface (allows ceiling/wall hold). */
            ax -= pool->cnx[i] * KV_ADHESION_ACCEL;
            ay -= pool->cny[i] * KV_ADHESION_ACCEL;
            az -= pool->cnz[i] * KV_ADHESION_ACCEL;
        }

        float target_dx = 1.0f, target_dy = 1.0f, target_dz = 1.0f;
        if (controls != NULL) {
            const KvBodyControl *ctrl = &controls[i];
            ax += ctrl->move_dir[0] * KV_MOVE_ACCEL;
            ay += ctrl->move_dir[1] * KV_MOVE_ACCEL;
            az += ctrl->move_dir[2] * KV_MOVE_ACCEL;
            if (ctrl->wants_hop && pool->grounded[i]) {
                pool->vx[i] += pool->cnx[i] * ctrl->hop_impulse;
                pool->vy[i] += pool->cny[i] * ctrl->hop_impulse;
                pool->vz[i] += pool->cnz[i] * ctrl->hop_impulse;
                pool->grounded[i] = 0u;
                pool->dv_xx[i] -= 1.2f * pool->cnx[i];
                pool->dv_yy[i] += 2.4f;
                pool->dv_zz[i] -= 1.2f * pool->cnz[i];
            }
            target_dx = mu_clamp(1.0f + ctrl->stretch[0], min_diag, max_diag);
            target_dy = mu_clamp(1.0f + ctrl->stretch[1], min_diag, max_diag);
            target_dz = mu_clamp(1.0f + ctrl->stretch[2], min_diag, max_diag);
        }

        float lin_damp = expf(-KV_AIR_DRAG * h);
        pool->vx[i] = (pool->vx[i] + ax * h) * lin_damp;
        pool->vy[i] = (pool->vy[i] + ay * h) * lin_damp;
        pool->vz[i] = (pool->vz[i] + az * h) * lin_damp;

        pool->px[i] += pool->vx[i] * h;
        pool->py[i] += pool->vy[i] * h;
        pool->pz[i] += pool->vz[i] * h;

        /* 2. Tensor deformation spring D'' = -k(D - target) - cD' (semi-implicit). */
        pool->dv_xx[i] += (-k * (pool->d_xx[i] - target_dx) - c * pool->dv_xx[i]) * h;
        pool->dv_yy[i] += (-k * (pool->d_yy[i] - target_dy) - c * pool->dv_yy[i]) * h;
        pool->dv_zz[i] += (-k * (pool->d_zz[i] - target_dz) - c * pool->dv_zz[i]) * h;
        pool->dv_xy[i] += (-k * pool->d_xy[i] - c * pool->dv_xy[i]) * h;
        pool->dv_xz[i] += (-k * pool->d_xz[i] - c * pool->dv_xz[i]) * h;
        pool->dv_yz[i] += (-k * pool->d_yz[i] - c * pool->dv_yz[i]) * h;

        pool->d_xx[i] += pool->dv_xx[i] * h;
        pool->d_yy[i] += pool->dv_yy[i] * h;
        pool->d_zz[i] += pool->dv_zz[i] * h;
        pool->d_xy[i] += pool->dv_xy[i] * h;
        pool->d_xz[i] += pool->dv_xz[i] * h;
        pool->d_yz[i] += pool->dv_yz[i] * h;

        /* 3. Plane contacts (floor, slopes, walls, ceilings) with rolling friction. */
        uint8_t was_grounded = pool->grounded[i];
        uint8_t is_adhesive  = (uint8_t)((pool->traits[i] & KV_TRAIT_ADHESION) != 0u);
        pool->grounded[i] = 0u;
        for (uint32_t p = 0; p < col->plane_count; ++p) {
            const float *pn = col->planes[p].n;
            /* Effective radius along plane normal from diagonal tensor approximation. */
            float rn = r * sqrtf(pool->d_xx[i] * pn[0] * pn[0]
                               + pool->d_yy[i] * pn[1] * pn[1]
                               + pool->d_zz[i] * pn[2] * pn[2] + 1e-4f);
            float dist = pn[0] * pool->px[i] + pn[1] * pool->py[i] + pn[2] * pool->pz[i] - col->planes[p].d;
            float stick_skin = (was_grounded && is_adhesive) ? KV_ADHESION_SKIN_M : 0.0f;
            if (dist < rn + stick_skin) {
                if (dist < rn) {
                    float pen = rn - dist;
                    pool->px[i] += pn[0] * pen;
                    pool->py[i] += pn[1] * pen;
                    pool->pz[i] += pn[2] * pen;
                }

                float vn = pool->vx[i] * pn[0] + pool->vy[i] * pn[1] + pool->vz[i] * pn[2];
                if (dist < rn && vn < 0.0f) {
                    float rest = is_adhesive ? 0.0f : KV_CONTACT_REST;
                    float imp = -vn * (1.0f + rest);
                    pool->vx[i] += pn[0] * imp;
                    pool->vy[i] += pn[1] * imp;
                    pool->vz[i] += pn[2] * imp;
                    apply_contact_squash(pool, i, pn, -vn, ms);

                    /* Tangential friction drives rolling angular velocity w = (n x v_t) / r. */
                    float vtx = pool->vx[i] - pn[0] * (pool->vx[i] * pn[0] + pool->vy[i] * pn[1] + pool->vz[i] * pn[2]);
                    float vty = pool->vy[i] - pn[1] * (pool->vx[i] * pn[0] + pool->vy[i] * pn[1] + pool->vz[i] * pn[2]);
                    float vtz = pool->vz[i] - pn[2] * (pool->vx[i] * pn[0] + pool->vy[i] * pn[1] + pool->vz[i] * pn[2]);
                    float vt_len = sqrtf(vtx * vtx + vty * vty + vtz * vtz);
                    if (vt_len > 1e-5f) {
                        float inv_vt = 1.0f / vt_len;
                        float drop = mu_clamp(mu * imp, 0.0f, vt_len);
                        pool->vx[i] -= vtx * inv_vt * drop;
                        pool->vy[i] -= vty * inv_vt * drop;
                        pool->vz[i] -= vtz * inv_vt * drop;

                        float n_vec[3] = { pn[0], pn[1], pn[2] };
                        float vt_vec[3] = { vtx, vty, vtz };
                        float roll_axis[3];
                        mu_vec3_cross(roll_axis, n_vec, vt_vec);
                        float inv_r = 1.0f / (r > 0.1f ? r : 0.1f);
                        pool->wx[i] = mu_lerp(pool->wx[i], roll_axis[0] * inv_r, 0.35f);
                        pool->wy[i] = mu_lerp(pool->wy[i], roll_axis[1] * inv_r, 0.35f);
                        pool->wz[i] = mu_lerp(pool->wz[i], roll_axis[2] * inv_r, 0.35f);
                    }
                }
                pool->grounded[i] = 1u;
                pool->cnx[i] = pn[0];
                pool->cny[i] = pn[1];
                pool->cnz[i] = pn[2];
            }
        }

        /* 4. Squeeze gaps: compress X if body fits within max_strain; otherwise push out. */
        for (uint32_t g = 0; g < col->gap_count; ++g) {
            const KvGap *gap = &col->gaps[g];
            float dy = fabsf(pool->py[i] - gap->center[1]);
            float dz = fabsf(pool->pz[i] - gap->center[2]);
            if (dy < gap->half_height_y && dz < gap->half_len_z) {
                float min_x = 2.0f * r * min_diag;
                float req_dx = gap->width / (2.0f * r);
                if (gap->width < min_x) {
                    /* Too narrow even at max strain: eject cleanly along Z. */
                    float sign = (pool->pz[i] >= gap->center[2]) ? 1.0f : -1.0f;
                    pool->pz[i] = gap->center[2] + sign * (gap->half_len_z + r * 0.1f);
                    pool->vz[i] = sign * fabsf(pool->vz[i]) * 0.25f;
                } else if (req_dx < 1.0f) {
                    pool->d_xx[i] = req_dx;
                    pool->dv_xx[i] *= 0.25f;
                }
            }
        }

        /* 5. Orientation integration and volume preservation det(D) == 1. */
        float ang_damp = expf(-KV_ANG_DRAG * h);
        pool->wx[i] *= ang_damp;
        pool->wy[i] *= ang_damp;
        pool->wz[i] *= ang_damp;
        integrate_quat(&pool->qx[i], &pool->qy[i], &pool->qz[i], &pool->qw[i],
                       pool->wx[i], pool->wy[i], pool->wz[i], h);
        sym3_normalize_det(&pool->d_xx[i], &pool->d_yy[i], &pool->d_zz[i],
                           &pool->d_xy[i], &pool->d_xz[i], &pool->d_yz[i],
                           min_diag, max_diag);
    }

    /* 6. Soft body-to-body squish separation (inelastic — no billiard bounce). */
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t j = i + 1u; j < n; ++j) {
            float dx = pool->px[j] - pool->px[i];
            float dy = pool->py[j] - pool->py[i];
            float dz = pool->pz[j] - pool->pz[i];
            float min_d = pool->radius[i] + pool->radius[j];
            float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < min_d * min_d) {
                float d = sqrtf(d2 + 1e-8f);
                float nx = dx / d, ny = dy / d, nz = dz / d;
                float pen = 0.5f * (min_d - d);
                pool->px[i] -= nx * pen; pool->py[i] -= ny * pen; pool->pz[i] -= nz * pen;
                pool->px[j] += nx * pen; pool->py[j] += ny * pen; pool->pz[j] += nz * pen;

                float rvx = pool->vx[j] - pool->vx[i];
                float rvy = pool->vy[j] - pool->vy[i];
                float rvz = pool->vz[j] - pool->vz[i];
                float rvn = rvx * nx + rvy * ny + rvz * nz;
                if (rvn < 0.0f) {
                    float imp = -0.5f * rvn * (1.0f + KV_CONTACT_REST);
                    pool->vx[i] -= nx * imp; pool->vy[i] -= ny * imp; pool->vz[i] -= nz * imp;
                    pool->vx[j] += nx * imp; pool->vy[j] += ny * imp; pool->vz[j] += nz * imp;
                    float n_pos[3] = { nx, ny, nz };
                    float n_neg[3] = { -nx, -ny, -nz };
                    apply_contact_squash(pool, i, n_neg, -rvn * 0.5f, KV_FAMILY_PARAMS[pool->family[i]].max_strain);
                    apply_contact_squash(pool, j, n_pos, -rvn * 0.5f, KV_FAMILY_PARAMS[pool->family[j]].max_strain);
                }
            }
        }
    }
}

void step_bodies(KvBodyPool *MU_RESTRICT pool,
                 const KvBodyControl *MU_RESTRICT controls,
                 const KvWorldColliders *MU_RESTRICT col,
                 float dt_sec) {
    MU_ASSERT(pool != NULL && col != NULL);
    for (uint32_t i = 0; i < pool->count; ++i) {
        pool->prev_px[i] = pool->px[i];
        pool->prev_py[i] = pool->py[i];
        pool->prev_pz[i] = pool->pz[i];
    }
    float h = dt_sec / (float)KV_BODY_SUBSTEPS;
    for (uint32_t s = 0; s < KV_BODY_SUBSTEPS; ++s) {
        step_body_substep(pool, controls, col, h);
    }
}
