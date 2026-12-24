/* THIRD PERSON: his own hold for each weapon (tools\mpbody\hold_editor). The same arithmetic as pose.js of the editor: change both together
 * (tools\mpbody\hold_editor\test_pose.py compares them).
 * v[76]: 0..5 the whole hold (gun and both hands) against the body, 6..11 the gun in the hands, 12..17 right hand, 18..23 left hand (each: right, forward,
 * up in cm, yaw right, muzzle / fingers up, roll in degrees, along the gun's axes; a hand turns about its wrist), 24 / 25 right / left elbow swing
 * (degrees), 26.. left then right hand, thumb..little finger: bend of the three joints, spread, twist (degrees).
 * t: 12 x 3x4 rows, bind -> pose: bones 0..10 of the hold, 11 = the weapon socket (comes back as the gun's place). jt: 30 x 12 (fingers.bin joints).
 * fr: 30 finger bones, 3x4. */
#ifndef TP_HOLD_H
#define TP_HOLD_H
#include <math.h>
#include <string.h>
#define TPH_NV 76
static void thd_mul(float *o, const float *a, const float *b)
{
    float r[12];
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + (j == 3 ? a[i * 4 + 3] : 0.0f);
    memcpy(o, r, sizeof r);
}
static void thd_pt(float *o, const float *m, const float *p)
{
    float r[3];
    int i;
    for (i = 0; i < 3; i++)
        r[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2] + m[i * 4 + 3];
    memcpy(o, r, sizeof r);
}
static float thd_dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void thd_cross(float *o, const float *a, const float *b)
{
    float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x; o[1] = y; o[2] = z;
}
static float thd_norm(float *a)
{
    float l = sqrtf(thd_dot(a, a)), k = l > 1e-9f ? 1.0f / l : 0.0f;
    a[0] *= k; a[1] *= k; a[2] *= k;
    return l;
}
/* inverse of a rotation times one scale, with a translation */
static void thd_inv(float *o, const float *m)
{
    float s = m[0] * m[0] + m[4] * m[4] + m[8] * m[8], r[12];
    int i, j;
    s = s > 1e-9f ? 1.0f / s : 0.0f;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++)
            r[i * 4 + j] = m[j * 4 + i] * s;
        r[i * 4 + 3] = -(r[i * 4] * m[3] + r[i * 4 + 1] * m[7] + r[i * 4 + 2] * m[11]);
    }
    memcpy(o, r, sizeof r);
}
/* the turn by a (rad) about the unit axis u through the point p */
static void thd_rot(float *o, const float *u, float a, const float *p)
{
    float c = cosf(a), s = sinf(a), k = 1.0f - c;
    int i;
    o[0] = c + k * u[0] * u[0];        o[1] = k * u[0] * u[1] - s * u[2]; o[2] = k * u[0] * u[2] + s * u[1];
    o[4] = k * u[0] * u[1] + s * u[2]; o[5] = c + k * u[1] * u[1];        o[6] = k * u[1] * u[2] - s * u[0];
    o[8] = k * u[0] * u[2] - s * u[1]; o[9] = k * u[1] * u[2] + s * u[0]; o[10] = c + k * u[2] * u[2];
    for (i = 0; i < 3; i++)
        o[i * 4 + 3] = p[i] - (o[i * 4] * p[0] + o[i * 4 + 1] * p[1] + o[i * 4 + 2] * p[2]);
}
/* six numbers (cm, degrees) -> matrix */
static void thd_off(float *o, const float *v)
{
    const float d = 0.0174532925f;
    float y = -v[3] * d, p = v[4] * d, q = v[5] * d, cy = cosf(y), sy = sinf(y), cp = cosf(p), sp = sinf(p), cq = cosf(q), sq = sinf(q);
    o[0] = cy * cq - sy * sp * sq; o[1] = -sy * cp; o[2] = cy * sq + sy * sp * cq; o[3] = v[0] * 0.01f;
    o[4] = sy * cq + cy * sp * sq; o[5] = cy * cp;  o[6] = sy * sq - cy * sp * cq; o[7] = v[1] * 0.01f;
    o[8] = -cp * sq;               o[9] = sp;       o[10] = cp * cq;               o[11] = v[2] * 0.01f;
}
/* turn that takes the axes (e, n x e, n) to (e1, n1 x e1, n1), moving the point p to p1 */
static void thd_frame(float *o, const float *e, const float *n, const float *e1, const float *n1, const float *p, const float *p1)
{
    float m[3], m1[3];
    int i, j;
    thd_cross(m, n, e); thd_cross(m1, n1, e1);
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++)
            o[i * 4 + j] = e1[i] * e[j] + m1[i] * m[j] + n1[i] * n[j];
        o[i * 4 + 3] = p1[i] - (o[i * 4] * p[0] + o[i * 4 + 1] * p[1] + o[i * 4 + 2] * p[2]);
    }
}
static void thd_arm(float *t, int h, const float *S, const float *Si, const float *S1, const float *v, float swing)
{
    static const float bj[2][3][3] = {       /* shoulder, elbow, wrist of the multiplayer skeleton in bind space: left, right */
        { { -0.17133f, -0.00952f, 1.37900f }, { -0.37072f, -0.00981f, 1.17962f }, { -0.53872f, -0.00952f, 1.01161f } },
        { { 0.17417f, -0.00952f, 1.38065f }, { 0.37496f, -0.00979f, 1.17987f }, { 0.53936f, -0.00952f, 1.01546f } } };
    float *U = t + (h ? 8 : 4) * 12, *F = U + 12, *H = U + 24;
    float H0[12], H1[12], O[12], w[3], P[3], E[3], W[3], W1[3], E1[3], x0[3], x1[3], p0[3], p1[3], n0[3], n1[3], e[3], e1[3], R[12], Q[12], Hi[12];
    float L1, L2, D, mx, mn, c, s;
    int i;
    for (i = 0; i < 6 && v[i] == 0.0f; i++) ;
    if (i == 6 && swing == 0.0f && !memcmp(S, S1, 48))
        return;
    memcpy(H0, H, 48);
    thd_mul(H1, Si, H);                                  /* the hand in the gun's space */
    thd_pt(w, H1, bj[h][2]);
    thd_off(O, v);
    for (i = 0; i < 3; i++)                              /* turned about the wrist, then moved */
        O[i * 4 + 3] += w[i] - (O[i * 4] * w[0] + O[i * 4 + 1] * w[1] + O[i * 4 + 2] * w[2]);
    thd_mul(H1, O, H1);
    thd_mul(H1, S1, H1);
    thd_pt(P, U, bj[h][0]); thd_pt(E, U, bj[h][1]); thd_pt(W, H, bj[h][2]); thd_pt(W1, H1, bj[h][2]);
    for (i = 0; i < 3; i++) { x0[i] = W[i] - P[i]; x1[i] = W1[i] - P[i]; e[i] = E[i] - P[i]; p0[i] = W[i] - E[i]; }
    L1 = sqrtf(thd_dot(e, e)); L2 = sqrtf(thd_dot(p0, p0));
    thd_norm(x0); D = thd_norm(x1);
    mx = (L1 + L2) * 0.998f; mn = fabsf(L1 - L2) + 0.03f;
    c = D > mx ? mx : D < mn ? mn : D;
    for (i = 0; i < 3; i++) { s = x1[i] * (c - D); W1[i] += s; H1[i * 4 + 3] += s; }      /* out of reach: the hand stops where the arm ends */
    D = c;
    s = thd_dot(e, x0);
    for (i = 0; i < 3; i++) p0[i] = e[i] - x0[i] * s;
    if (thd_norm(p0) < 1e-3f) {                          /* a straight arm: the elbow points down */
        p0[0] = x0[0] * x0[2]; p0[1] = x0[1] * x0[2]; p0[2] = x0[2] * x0[2] - 1.0f;
        thd_norm(p0);
    }
    thd_norm(e);
    thd_cross(n0, x0, p0);
    thd_cross(w, x0, x1);                                /* the shortest turn old -> new reach direction carries the elbow's side along */
    s = thd_norm(w); c = thd_dot(x0, x1);
    {
        static const float z[3] = { 0, 0, 0 };
        if (s > 1e-6f) { thd_rot(R, w, atan2f(s, c), z); thd_pt(p1, R, p0); } else memcpy(p1, p0, 12);
        if (swing != 0.0f) { thd_rot(R, x1, swing * 0.0174532925f, z); thd_pt(p1, R, p1); }
    }
    thd_cross(n1, x1, p1);
    c = (L1 * L1 + D * D - L2 * L2) / (2.0f * L1 * D);
    c = c > 1.0f ? 1.0f : c < -1.0f ? -1.0f : c;
    s = sqrtf(1.0f - c * c);
    for (i = 0; i < 3; i++) { e1[i] = x1[i] * c + p1[i] * s; E1[i] = P[i] + e1[i] * L1; }
    thd_frame(R, e, n0, e1, n1, P, P);
    thd_mul(U, R, U);
    for (i = 0; i < 3; i++) { e[i] = W[i] - E[i]; e1[i] = W1[i] - E1[i]; }
    thd_norm(e); thd_norm(e1);
    thd_frame(R, e, n0, e1, n1, E, E1);
    thd_mul(F, R, F);
    /* the forearm takes half of the hand's twist */
    thd_inv(Hi, H0); thd_mul(Q, H1, Hi);
    R[3] = R[7] = R[11] = 0.0f;
    thd_inv(Hi, R); thd_mul(Q, Q, Hi);
    c = 1.0f + Q[0] + Q[5] + Q[10];
    if (c > 0.01f) {
        float qw = 0.5f * sqrtf(c), qv[3], a;
        qv[0] = (Q[9] - Q[6]) / (4.0f * qw); qv[1] = (Q[2] - Q[8]) / (4.0f * qw); qv[2] = (Q[4] - Q[1]) / (4.0f * qw);
        a = 2.0f * atan2f(thd_dot(qv, e1), qw);
        if (fabsf(a) > 1e-4f) { thd_rot(R, e1, a * 0.5f, E1); thd_mul(F, R, F); }
    }
    memcpy(H, H1, 48);
}
static void thd_fingers(const float *t, const float *v, const float *jt, float *fr)
{
    const float d = 0.0174532925f;
    int h, k, j;
    for (h = 0; h < 2; h++)
        for (k = 0; k < 5; k++) {
            const float *c = v + 26 + h * 25 + k * 5, *up = t + (h ? 10 : 6) * 12;
            for (j = 0; j < 3; j++) {
                const float *q = jt + ((h * 5 + k) * 3 + j) * 12;
                float *o = fr + ((h * 5 + k) * 3 + j) * 12, R[12], A[12];
                thd_rot(R, q + 3, c[j] * d, q);
                if (!j) {
                    thd_rot(A, q + 6, c[3] * d, q); thd_mul(R, A, R);
                    thd_rot(A, q + 9, c[4] * d, q); thd_mul(R, R, A);
                }
                thd_mul(o, up, R);
                up = o;
            }
        }
}
static void tp_hold_apply(float *t, const float *v, const float *jt, float *fr)
{
    float S[12], Si[12], S1[12], O[12];
    int i;
    memcpy(S, t + 132, 48);
    thd_inv(Si, S);
    memcpy(S1, S, 48);
    for (i = 0; i < 6 && v[i] == 0.0f; i++) ;
    if (i < 6) { thd_off(O, v); thd_mul(S1, S, O); }
    thd_arm(t, 1, S, Si, S1, v + 12, v[24]);
    thd_arm(t, 0, S, Si, S1, v + 18, v[25]);
    thd_off(O, v + 6);
    thd_mul(t + 132, S1, O);
    if (jt && fr)
        thd_fingers(t, v, jt, fr);
}
#endif
