// Amy's Triangle Jump pose. Only data from the local game is read.
#include "anim_retarget.h"
#include "bytes.h"
#include "disc_assets.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

namespace sh::anim {
// RW compressed keyframes (0x18 bytes: prev, time, quat xyzw + translation xyz as 16-bit floats with
// a 4-bit exponent biased to 112, translation scaled by the animation's {offset, scalar} custom data).
float KfDec(uint16_t c) {
    if ((c & 0x7FFFu) == 0u)
        return 0.0f;
    const uint32_t b = (uint32_t(c) & 0x8000u) << 16 | ((((uint32_t(c) >> 11) & 0xFu) + 112u) << 23) | (uint32_t(c) & 0x7FFu) << 12;
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
uint16_t KfEnc(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    int e = int((b >> 23) & 0xFFu);
    uint32_t m = ((b & 0x7FFFFFu) + 0x800u) >> 12;
    if (m == 0x800u) {
        m = 0u;
        ++e;
    }
    if (e < 112)
        return 0u;
    if (e > 127) {
        e = 127;
        m = 0x7FFu;
    }
    return uint16_t(((b >> 16) & 0x8000u) | uint32_t(e - 112) << 11 | m);
}
void PutBe32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
void PutBe16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }

bool Pack(const Tracks& L, uint32_t up, uint32_t address, uint32_t limit, uint32_t& nn, bool closeLoop) {
    constexpr uint32_t K = 24;
    const uint32_t M = uint32_t(L.size());
    // RW order: t0 key per node, second key per node, then each key by its previous key's time
    struct Ref {
        float prevT;
        uint32_t order, j, i;
    };
    std::vector<Ref> rest;
    nn = 0;
    for (uint32_t j = 0; j < M; ++j) {
        if (L[j].size() < 2u)
            return false;
        nn += uint32_t(L[j].size());
        for (uint32_t i = 2; i < L[j].size(); ++i)
            rest.push_back({L[j][i - 1u].t, L[j][i].order, j, i});
    }
    std::stable_sort(rest.begin(), rest.end(), [](const Ref& x, const Ref& y) {
        return x.prevT != y.prevT ? x.prevT < y.prevT : x.order < y.order;
    });
    const uint32_t size = (nn * up + 0x1Fu) & ~0x1Fu;  // what the loader will read
    if (address > limit || size > limit - address)
        return false;
    uint8_t* dst = AramPtr(address, size);
    if (!dst)
        return false;
    std::memset(dst, 0, size);
    std::vector<std::vector<int>> at(M);
    uint32_t o = 0;
    auto put = [&](uint32_t j, uint32_t i) {
        uint8_t* d = dst + o * K;
        std::memcpy(d, L[j][i].raw, K);
        if (i > 0u)  // t0 keys keep their stored prev
            PutBe32(d, uint32_t((at[j][i - 1u] - int(o)) * int(K)));
        at[j].push_back(int(o++));
    };
    for (uint32_t i = 0; i < 2u; ++i)
        for (uint32_t j = 0; j < M; ++j)
            put(j, i);
    for (const Ref& r : rest)
        put(r.j, r.i);
    if (o != nn)
        return false;
    if (closeLoop)
        for (uint32_t j = 0; j < M; ++j)
            PutBe32(dst + j*K, (uint32_t(at[j].back()) - j)*K);
    return true;
}

namespace {
using Bytes = std::vector<uint8_t>;
using Q = std::array<float, 4>;
using V = std::array<float, 3>;
struct Bone {
    Q rest;
    V pos;
    int parent;
    int track = -1;
};
float Float(const uint8_t* p) { return std::bit_cast<float>(Le32(p)); }

Q Mul(const Q& a, const Q& b) {
    return {a[3]*b[0]+a[0]*b[3]+a[1]*b[2]-a[2]*b[1],
            a[3]*b[1]-a[0]*b[2]+a[1]*b[3]+a[2]*b[0],
            a[3]*b[2]+a[0]*b[1]-a[1]*b[0]+a[2]*b[3],
            a[3]*b[3]-a[0]*b[0]-a[1]*b[1]-a[2]*b[2]};
}
float Dot(const Q& a, const Q& b) {
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]+a[3]*b[3];
}
bool Unit(Q& q) {
    const float n = Dot(q, q);
    if (!(n > 0.5f && n < 1.5f))
        return false;
    const float s = 1.0f / std::sqrt(n);
    for (float& x : q)
        x *= s;
    return true;
}

// RW stores right, up and at consecutively. Select the largest component near half turns.
bool Rest(const uint8_t* p, Bone& b) {
    float m[3][3];
    for (int i = 0; i < 3; ++i) {
        b.pos[i] = Float(p + 36 + i * 4);
        if (!(std::abs(b.pos[i]) < 16.0f))
            return false;
        for (int j = 0; j < 3; ++j) {
            m[i][j] = Float(p + 12*j + 4*i);
            if (!(std::abs(m[i][j]) < 1.01f))
                return false;
        }
    }
    const float tr = m[0][0]+m[1][1]+m[2][2];
    Q& q = b.rest;
    if (tr > 0) {
        q = {m[2][1]-m[1][2], m[0][2]-m[2][0], m[1][0]-m[0][1], 1+tr};
        for (float& x : q)
            x /= 2 * std::sqrt(1+tr);
    } else {
        int i = m[0][0] > m[1][1] ? 0 : 1;
        if (m[2][2] > m[i][i])
            i = 2;
        const int j = (i+1)%3, k = (i+2)%3;
        const float s = 1 + m[i][i] - m[j][j] - m[k][k];
        if (!(s > 0))
            return false;
        q[i] = s;
        q[j] = m[i][j]+m[j][i];
        q[k] = m[i][k]+m[k][i];
        q[3] = m[k][j]-m[j][k];
        for (float& x : q)
            x /= 2 * std::sqrt(s);
    }
    return Unit(q);
}

bool Extract(const char* archive, const char* name, Bytes& data) {
    return disc::OneFile(disc::ReadAll(g_game_dir / "files" / "playmodel" / archive), name, data);
}

// Only the game's locator DFF layout is supported. Resolve track indices via HAnim IDs,
// since DFF sibling order and HAnim traversal order differ even on the original disc.
template<size_t N>
bool Skeleton(const char* archive, const char* file, std::array<Bone,N>& bones) {
    Bytes b;
    if (!Extract(archive, file, b) || b.size() < 64 + 56*N || Le32(&b[36]) != 14 || Le32(&b[60]) != N)
        return false;
    std::array<uint32_t,N> ids{};
    std::array<int,256> track;
    track.fill(-1);
    size_t off = 64 + 56*N;
    bool found = false;
    for (size_t i = 0; i < N; ++i) {
        const auto* p = &b[64 + 56*i];
        bones[i].parent = int32_t(Le32(p + 48));
        if (!Rest(p, bones[i]) || off+12 > b.size() || Le32(&b[off]) != 3)
            return false;
        const size_t end = off + 12 + Le32(&b[off+4]);
        if (end > b.size())
            return false;
        off += 12;
        while (off < end) {
            if (end-off < 12)
                return false;
            const size_t len = Le32(&b[off+4]);
            if (len > end-off-12)
                return false;
            if (Le32(&b[off]) == 0x11E) {
                if (len < 12)
                    return false;
                ids[i] = Le32(&b[off+16]);
                if (Le32(&b[off+20])) {
                    if (found || Le32(&b[off+20]) != N-1 || len < 20 + 12*(N-1))
                        return false;
                    found = true;
                    for (size_t j = 0; j < N-1; ++j) {
                        const uint32_t id = Le32(&b[off+32+12*j]);
                        if (id >= track.size() || track[id] != -1)
                            return false;
                        track[id] = int(j);
                    }
                }
            }
            off += 12 + len;
        }
    }
    std::array<bool,N> seen{};
    for (size_t i = 1; i < N; ++i) {
        if (ids[i] >= track.size() || track[ids[i]] < 0 || seen[track[ids[i]]])
            return false;
        bones[i].track = track[ids[i]];
        seen[bones[i].track] = true;
    }
    return found;
}

constexpr uint32_t kTable = 0x802AD280u;
constexpr uint32_t kDef = 0x8024B978u + 0x5Bu * 24u;
constexpr uint32_t kRun = 390;
constexpr uint32_t kAddr = kAramHostBase + kAramHostSize - kWallAramSize;

bool Build(uint32_t stride, uint32_t& count, float& duration) {
    std::array<Bone,58> son{};
    std::array<Bone,49> amy{};
    Bytes b;
    if (!Skeleton("so_dff.one", "SONIC_LOCATOR.DFF", son) ||
        !Skeleton("am_dff.one", "AMY_LOCATOR.DFF", amy) ||
        !Extract("so_anm.one", "SN_JUMP_WALL.ANM", b) || b.size() < 32 ||
        Le32(&b[0]) != 0x1B || Le32(&b[12]) != 0x100 || Le32(&b[16]) != 1)
        return false;
    const uint32_t n = Le32(&b[20]);
    duration = Float(&b[28]);
    if (n < 114 || n > 1024 || b.size() != 32 + 36*n || !(duration > 0 && duration < 10))
        return false;

    // DFF frame map: torso, arms, hands and pelvis, then both legs. Keep Amy's
    // extra frames at rest. Apply the source local rotation delta in the target bind pose.
    std::array<int,49> src{};
    for (int i = 1; i <= 33; ++i)
        src[i] = i;
    for (int i = 37; i <= 44; ++i)
        src[i] = i+13;
    std::array<int,57> target{};
    for (int i = 1; i <= 48; ++i) {
        if (!src[i])
            continue;
        const int parent = amy[i].parent;
        if (parent < 0 || parent >= i || src[parent] != son[src[i]].parent)
            return false;
        target[son[src[i]].track] = i;
    }
    Tracks tracks(48);
    std::array<Q,48> last{};
    auto emit = [&](int frame, Q q, float t, uint32_t order, V motion = {}) {
        const Bone& a = amy[frame];
        auto& keys = tracks[a.track];
        if (!Unit(q) || !(t >= 0 && t <= duration) || (!keys.empty() && t < keys.back().t))
            return false;
        if (Dot(last[a.track], q) < 0)
            for (float& x : q)
                x = -x;
        last[a.track] = q;
        OutKey key{t, order, {}};
        PutBe32(key.raw + 4, std::bit_cast<uint32_t>(t));
        for (int j = 0; j < 4; ++j)
            PutBe16(key.raw + 8 + 2*j, KfEnc(q[j]));
        for (int j = 0; j < 3; ++j)
            PutBe16(key.raw + 16 + 2*j, KfEnc((a.pos[j] + motion[j]) / 16.0f));
        keys.push_back(key);
        return true;
    };
    std::vector<int> node(n);
    for (uint32_t i = 0; i < n; ++i) {
        const auto* p = &b[32 + i*36];
        const uint32_t prev = Le32(p+32);
        if (i < 57)
            node[i] = int(i);
        else if (prev % 36 == 0 && prev/36 < i)
            node[i] = node[prev/36];
        else
            return false;
        const int frame = target[node[i]];
        if (!frame)
            continue;
        const auto& r = son[src[frame]].rest;
        Q q{Float(p+4), Float(p+8), Float(p+12), Float(p+16)};
        q = Mul(amy[frame].rest, Mul(Q{-r[0],-r[1],-r[2],r[3]}, q));
        // Keep limb offsets local to Amy. The pelvis carries the crouch relative to bind height.
        V motion{};
        if (frame == 2) {
            for (int j = 0; j < 3; ++j) {
                motion[j] = Float(p + 20 + 4*j) - son[src[frame]].pos[j];
                if (!(std::abs(motion[j]) < 8.0f))
                    return false;
            }
        }
        if (!emit(frame, q, Float(p), i, motion))
            return false;
    }
    for (int i = 1; i <= 48; ++i)
        if (!src[i] && (!emit(i, amy[i].rest, 0, n) || !emit(i, amy[i].rest, duration, n+1)))
            return false;
    for (const auto& keys : tracks)
        if (keys.size() < 2 || keys.front().t != 0 || keys.back().t != duration)
            return false;
    return Pack(tracks, stride, kAddr, kAddr+kWallAramSize, count, true);
}

// These name slots have no clips in the shipped archives. Keep the entry private
// to this player and remove it before the guest can free a host-only ARAM handle.
struct Wall {
    uint32_t owner, id, header, oldId;
};
Wall wall{};

uint32_t Heap(PPCContext& ctx, uint32_t fn, uint32_t arg) {
    const PPCContext saved = ctx;
    ctx.r[3] = arg;
    ctx.lr = 0;
    CallGuest(ctx, fn);
    const uint32_t ret = uint32_t(ctx.r[3]);
    ctx = saved;
    return ret;
}

// Immutable while the game runs. The packed keys live above Super's arena.
// No archive lookups, decompression or key construction during stage loading or play.
struct PreparedWall {
    std::array<uint32_t,4> slots{};
    uint32_t count = 0;
    float duration = 0;
};
PreparedWall prepared;
constexpr uint32_t kMaxStride = 64;
}  // namespace

void PrepareWall() {
    prepared = {};
    if (!Build(kMaxStride, prepared.count, prepared.duration)) {
        prepared = {};
        Log("anim: Amy jump_wall unavailable, keeping original definition");
        return;
    }
    // A mod could supply one of the normally absent damage clips later in the stage.
    size_t next = 0;
    for (uint32_t first : {346u, 715u}) {
        const char* file = first == 346 ? "ro_anm.one" : "be_anm.one";
        const auto path = DvdHostPath(file);
        std::error_code ec;
        if (path.empty() || !std::filesystem::equivalent(path, g_game_dir / "files" / "playmodel" / file, ec))
            continue;
        const Bytes archive = disc::ReadAll(path);
        if (archive.size() < 24)
            continue;
        for (uint32_t id : {first, first+1}) {
            const auto name = ReadCString(Read32(0x80258E84u + 4*id), 64);
            Bytes extra;
            if (!name.empty() && !disc::OneFile(archive, name.c_str(), extra))
                prepared.slots[next++] = id;
        }
    }
    Log("anim: Amy jump_wall prepared keys %u slots %u", prepared.count, unsigned(next));
}

void AmyLoaded(PPCContext& ctx, uint32_t player) {
    if (!prepared.slots[0] || wall.owner || !IsGuestRam(player, 0x98Cu) ||
        ppc_ld8(g_base, player + 0x761) != 6 || Read16(kDef) != kRun || Read16(kDef+4) != 0x5B)
        return;

    const uint32_t run = Read32(kTable + kRun*16 + 8);
    if (!IsGuestRam(run, 24)) {
        Log("anim: Amy jump_wall skipped, missing run header");
        return;
    }
    const uint32_t interp = Read32(run);
    if (!IsGuestRam(interp, 48) || Read32(interp+8) != 24 || Read32(interp+0x2C) != 24) {
        Log("anim: Amy jump_wall skipped, unsupported interpolator %08X", interp);
        return;
    }
    const uint32_t stride = Read32(interp+4);
    if (stride < 24 || stride > kMaxStride)
        return;
    // Reserve only the private header at player load. No guest slot, definition or
    // resident key buffer is changed until the first enabled wall request.
    const uint32_t hdr = Heap(ctx, 0x80012994u, 0x30u);
    if (!IsGuestRam(hdr, 48)) {
        Log("anim: Amy jump_wall skipped, header allocation failed");
        return;
    }
    Write32(hdr, interp);
    Write32(hdr+4, prepared.count);
    Write32(hdr+8, Read32(run+8));
    Write32(hdr+12, std::bit_cast<uint32_t>(prepared.duration));
    Write32(hdr+16, 0);
    Write32(hdr+20, hdr+24);
    for (uint32_t j = 0; j < 3; ++j) {
        Write32(hdr+24+4*j, 0);
        Write32(hdr+36+4*j, std::bit_cast<uint32_t>(16.0f));
    }
    wall = {player, 0, hdr, 0};
    Log("anim: Amy jump_wall ready keys %u upload %u", prepared.count, (prepared.count*stride+31u)&~31u);
}

void WallRequested(uint32_t player) {
    if (!wall.owner || wall.owner != player || Read16(player+0x8AE) != 0x5B)
        return;
    if (!MovesetEnabled()) {
        // A chain already in flight can reach another wall after switching off.
        // 5A is the same stock mid_run as the original 5B. Never repoint a cached key.
        if (wall.id && Read16(kDef) == wall.id && Read16(kDef-24) == kRun)
            Write16(player+0x8AE, 0x5A);
        return;
    }
    if (wall.id || Read16(kDef) != kRun || Read16(kDef+4) != 0x5B)
        return;
    // A third-party move may have already cached the old definition.
    for (uint32_t ap : {player+0x8ACu, player+0x91Cu})
        if (Read32(ap+0x30) == kDef-0x5B*24)
            for (unsigned i = 0; i < 14; ++i)
                if (Read16(ap+0x44+2*i) == 0x5B)
                    return;
    for (uint32_t id : prepared.slots) {
        if (!id)
            break;
        const uint32_t e = kTable + 16*id;
        if (Read32(e+4) || Read32(e+8) || Read32(e+12))
            continue;
        wall.id = id;
        wall.oldId = Read32(e);
        Write32(e, id);
        Write32(e+8, wall.header);
        Write32(e+12, kAddr);
        Write32(e+4, 1u << 6);
        Write16(kDef, uint16_t(id));
        return;
    }
}

void AmyRelease(PPCContext& ctx, uint32_t player) {
    if (!wall.owner || wall.owner != player)
        return;
    const Wall old = wall;
    wall = {};
    if (!old.id) {
        Heap(ctx, 0x800126C8u, old.header);
        return;
    }
    if (Read16(kDef) == old.id)
        Write16(kDef, uint16_t(kRun));
    const uint32_t e = kTable + old.id*16;
    if (Read32(e+8) != old.header || Read32(e+12) != kAddr)
        return;
    Write32(e+4, 0);
    Write32(e+8, 0);
    Write32(e+12, 0);
    Write32(e, old.oldId);
    if (const uint32_t buf = Read32(old.header+16); IsGuestRam(buf))
        Heap(ctx, 0x800126C8u, buf);
    Heap(ctx, 0x800126C8u, old.header);
    Log("anim: Amy jump_wall released id %u", old.id);
}
}  // namespace sh::anim
