// Main menu EXIT card, 100 % native: a rewrite of the main menu's Rt2dMaestro stream (MAIN.ANM, file 3
// of advertise/<lang>/adv_mainmenu.one) that adds a 5th card cloned from OPTIONS, before the game
// parses it (between Expand2 and Rt2dMaestroStreamRead, docs/re/menus/motor.md par. 6.2 and 11.3).
// The game's own reader, scene, keyframes and renderer then draw it like the other four cards.
//
// The stream is walked like the game reads it (par. 4, 5: sequential, driven by its counters; chunk
// sizes are not trusted) and everything new is APPENDED, since object, rep, label, cel, button and
// frame indices are positional:
//  - reps nReps, nReps+1: copies of the reps used by o1 (OPTIONS card) and o33 (OPTIONS lit card)
//    with their texture renamed (plain_tex / lit_tex, looked up by name in the current TXD);
//  - root children nHijos (card) and nHijos+1 (lit card): copies of o1 / o33 pointing at those reps,
//    each with a copy of its source's nested animation (appended after the last anim);
//  - root animation: every keyframe item of o1 gets a twin for the new card and every item of o33 one
//    for the new lit card, with the matrix moved by (dx, dy), so the card enters, leaves and hides
//    with OPTIONS in every segment; inside 'opt' (cursor on OPTIONS) the lit twin is not cloned and is
//    hidden on its first frame;
//  - segment 'exit' (frames N..N+L-1, a copy of 'opt'..'optented'): cursor frame o6 and flash o8 moved
//    to the new card, o33's items given to the new lit card, o33 hidden, and the OPTIONS button object
//    (an off-canvas pick region, button of the 'opt' cels) left out. The game replays the deltas from
//    frame 0 every tick, so the segment's first frame also carries whatever still differs from the
//    state 'opt' starts with (o33 shown, the flash left on at 'optented'): found by replaying here;
//  - one cel per new frame, FRAME labels exit/exited/exiteded/exitent/exitented, counters and the
//    0x1B1 / 0x1A5 / 0x1A9 / 0x1B0 chunk sizes (kept in the exporter's own relation).
// tools/re_menus/maestro_exit.py is the reference: both produce the same bytes (maestro_exit_test.cpp).

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "runtime.h"

namespace sh {
namespace {

constexpr uint32_t kRwVersion = 0x1400FFFFu;
constexpr int32_t kCard = 1;              // OPTIONS card (main_007)
constexpr int32_t kLit = 33;              // OPTIONS lit card (main_092)
constexpr int32_t kMoved[2] = {6, 8};     // cursor frame, A-press flash
constexpr size_t kMtxSize = 12 + 12 + 48 + 4;  // 0xD header, 0x1 header, f32[12], u32 type
constexpr size_t kMtxPos = 24 + 9 * 4;         // f32 pos.x, pos.y
constexpr int kNumLabels = 5;
const char* const kSrcLabels[kNumLabels] = {"opt", "opted", "opteded", "optent", "optented"};
const char* const kNewLabels[kNumLabels] = {"exit", "exited", "exiteded", "exitent", "exitented"};

uint32_t Rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void Wr32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}
void Put32(std::vector<uint8_t>& o, uint32_t v) {
    uint8_t b[4];
    Wr32(b, v);
    o.insert(o.end(), b, b + 4);
}
void PutF32(std::vector<uint8_t>& o, float v) { Put32(o, std::bit_cast<uint32_t>(v)); }

// Keyframe item ({mask, object} + payloads by mask), also used as the replayed state of an object
// (mask = the fields set so far).
struct Item {
    uint32_t mask = 0;
    int32_t obj = 0;
    std::array<uint8_t, kMtxSize> mtx{};  // 0x01 matrix chunk, as in the stream
    std::array<uint8_t, 16> cm{};         // 0x02 color offset
    std::array<uint8_t, 16> co{};         // 0x04 color multiplier
    std::array<uint8_t, 8> show{};        // 0x08 {visible, depth}
    std::array<uint8_t, 16> morph{};      // 0x10 morph
};

bool SameField(const Item& a, const Item& b, uint32_t bit) {
    switch (bit) {
    case 1: return a.mtx == b.mtx;
    case 2: return a.cm == b.cm;
    case 4: return a.co == b.co;
    case 8: return a.show == b.show;
    default: return a.morph == b.morph;
    }
}
void CopyField(Item& d, const Item& s, uint32_t bit) {
    switch (bit) {
    case 1: d.mtx = s.mtx; break;
    case 2: d.cm = s.cm; break;
    case 4: d.co = s.co; break;
    case 8: d.show = s.show; break;
    default: d.morph = s.morph; break;
    }
}
constexpr uint32_t kBits[5] = {1, 2, 4, 8, 0x10};

void Serialize(const Item& it, std::vector<uint8_t>& o) {
    Put32(o, it.mask);
    Put32(o, uint32_t(it.obj));
    if (it.mask & 1) o.insert(o.end(), it.mtx.begin(), it.mtx.end());
    if (it.mask & 2) o.insert(o.end(), it.cm.begin(), it.cm.end());
    if (it.mask & 4) o.insert(o.end(), it.co.begin(), it.co.end());
    if (it.mask & 8) o.insert(o.end(), it.show.begin(), it.show.end());
    if (it.mask & 0x10) o.insert(o.end(), it.morph.begin(), it.morph.end());
}

void Move(std::array<uint8_t, kMtxSize>& m, float dx, float dy) {
    float x = std::bit_cast<float>(Rd32(&m[kMtxPos]));
    float y = std::bit_cast<float>(Rd32(&m[kMtxPos + 4]));
    x = x + dx;
    y = y + dy;
    Wr32(&m[kMtxPos], std::bit_cast<uint32_t>(x));
    Wr32(&m[kMtxPos + 4], std::bit_cast<uint32_t>(y));
}

Item Twin(const Item& it, int32_t obj, bool move, float dx, float dy) {
    Item t = it;
    t.obj = obj;
    if (move && (t.mask & 1)) Move(t.mtx, dx, dy);
    return t;
}

Item ShowItem(int32_t obj, uint32_t visible, int32_t depth) {
    Item t;
    t.mask = 8;
    t.obj = obj;
    Wr32(&t.show[0], visible);
    Wr32(&t.show[4], uint32_t(depth));
    return t;
}

using State = std::map<int32_t, Item>;
void Apply(State& st, const std::vector<Item>& items) {
    for (const Item& it : items) {
        Item& o = st[it.obj];
        o.obj = it.obj;
        for (uint32_t bit : kBits)
            if (it.mask & bit) CopyField(o, it, bit);
        o.mask |= it.mask;
    }
}

// ---- scan: the game's read order, keeping the offsets the rewrite needs ----
struct Label {
    std::string name;
    uint32_t type;
    int32_t value;
};
struct Rep {
    size_t start, end;
    std::vector<std::pair<size_t, uint32_t>> names;  // texture name string payload: offset, size
};
struct Child {
    size_t start, end;
    std::vector<size_t> shapes;  // offsets of the shapes' rep index
};
struct Frame {
    size_t size_at, nitems_at, end;
    uint32_t size;
    uint8_t time[4], hdr[8];
    std::vector<Item> items;
};
struct Cel {
    int32_t label, frame;
    std::vector<int32_t> buttons;
};
struct Anim {
    size_t ncels_at, cels_end, pos_at, size_at, nframes_at, end;
    int32_t parent, pos;
    std::vector<Cel> cels;
    std::vector<Frame> frames;
};
struct Scan {
    size_t nlabels_at, labels_end, scene_size_at, nchildren_at, nreps_at, reps_end, children_end, nanims_at, end;
    std::vector<Label> labels;
    std::vector<Rep> reps;
    std::vector<Child> children;
    std::vector<int32_t> button_objs;
    std::vector<Anim> anims;
};

struct Reader {
    const uint8_t* b;
    size_t n, p = 0;
    bool bad = false;
    std::string why;

    Reader(const uint8_t* buf, size_t size) : b(buf), n(size) {}

    bool Need(size_t k) {
        if (!bad && k > n - p) Fail("truncated stream");
        return !bad;
    }
    void Fail(const char* w) {
        if (!bad) why = w;
        bad = true;
    }
    uint32_t U() {
        if (!Need(4)) return 0;
        uint32_t v = Rd32(b + p);
        p += 4;
        return v;
    }
    int32_t I() { return int32_t(U()); }
    void Skip(size_t k) {
        if (Need(k)) p += k;
    }
    void SkipN(int32_t count, size_t each) {
        if (count > 0 && Need(size_t(count) * each)) p += size_t(count) * each;
    }
    uint32_t Chunk(uint32_t id) {
        uint32_t t = U(), sz = U(), v = U();
        if (!bad && (t != id || v != kRwVersion)) Fail("unexpected chunk");
        return sz;
    }
    void Matrix() {
        Chunk(0xD);
        Chunk(1);
        Skip(48 + 4);
    }
    void Path(int depth = 0) {
        Chunk(0x1A1);
        if (U() != 1 && !bad) Fail("path version");
        uint32_t nodes = U(), flags = U();
        U();
        if (!bad && nodes > (n - p) / 24) Fail("path size");
        Skip(size_t(nodes) * 24);
        if (!bad && (flags & 4)) {
            if (depth > 64) return Fail("path depth");
            Path(depth + 1);
        }
    }
    // Returns true with the texture name payload if the brush is textured.
    bool Brush(size_t& name_at, uint32_t& name_size) {
        Chunk(0x1A2);
        if (U() != 1 && !bad) Fail("brush version");
        Skip(24 * 4 + 8);
        if (!U() || bad) return false;
        uint32_t sz = Chunk(6);
        if (bad || sz > n - p) {
            Fail("texture size");
            return false;
        }
        size_t end = p + sz;
        Chunk(1);
        Skip(4);
        name_size = Chunk(2);
        name_at = p;
        if (bad || name_size > n - p) {
            Fail("texture name");
            return false;
        }
        p = end;
        return true;
    }
    void Object(std::vector<size_t>& shapes, int depth) {
        if (depth > 64) return Fail("scene depth");
        U();
        uint32_t type = U();
        U();
        Skip(32);
        Matrix();
        if (bad) return;
        switch (type) {
        case 1: {
            uint32_t count = U();
            for (uint32_t k = 0; k < count && !bad; k++) Object(shapes, depth + 1);
            break;
        }
        case 2:
            shapes.push_back(p);
            U();
            break;
        case 3: Path(); break;
        case 4: {
            uint32_t len = U();
            U();
            Skip(size_t(len) + 1);
            len = U();
            Skip(size_t(len) + 1);
            size_t at = 0;
            uint32_t sz = 0;
            Brush(at, sz);
            break;
        }
        default: Fail("object type");
        }
    }
    Item KeyItem() {
        Item it;
        it.mask = U();
        it.obj = I();
        if (it.mask & ~0x1Fu) Fail("keyframe mask");
        auto take = [&](uint8_t* dst, size_t k) {
            if (Need(k)) {
                std::memcpy(dst, b + p, k);
                p += k;
            }
        };
        if (it.mask & 1) {
            size_t st = p;
            Matrix();
            if (!bad) std::memcpy(it.mtx.data(), b + st, kMtxSize);
        }
        if (it.mask & 2) take(it.cm.data(), 16);
        if (it.mask & 4) take(it.co.data(), 16);
        if (it.mask & 8) take(it.show.data(), 8);
        if (it.mask & 0x10) take(it.morph.data(), 16);
        return it;
    }
};

bool ScanStream(const uint8_t* buf, size_t size, Scan& s, std::string& why) {
    Reader r(buf, size);
    r.Chunk(0x1B1);
    r.Skip(4 + 16);
    s.nlabels_at = r.p;
    uint32_t nl = r.U();
    for (uint32_t k = 0; k < nl && !r.bad; k++) {
        uint32_t len = r.U();
        if (!r.Need(len)) break;
        const char* c = reinterpret_cast<const char*>(buf + r.p);
        const void* nul = std::memchr(c, 0, len);
        Label l;
        l.name.assign(c, nul ? size_t(static_cast<const char*>(nul) - c) : size_t(len));
        r.p += len;
        l.type = r.U();
        l.value = r.I();
        s.labels.push_back(std::move(l));
    }
    s.labels_end = r.p;
    if (r.I() <= 0 && !r.bad) r.Fail("no scene");
    s.scene_size_at = r.p + 4;
    r.Chunk(0x1A5);
    r.U();
    uint32_t root_type = r.U();
    r.U();
    r.Skip(32);
    r.Matrix();
    if (root_type != 1 && !r.bad) r.Fail("root is not a scene");
    s.nchildren_at = r.p;
    uint32_t nch = r.U();
    s.nreps_at = r.p;
    uint32_t nrep = r.U();
    for (uint32_t k = 0; k < nrep && !r.bad; k++) {
        Rep rep;
        rep.start = r.p;
        r.U();
        uint32_t nodes = r.U();
        for (uint32_t q = 0; q < nodes && !r.bad; q++) {
            if (!(r.U() & 4)) continue;
            r.I();
            r.Path();
            size_t at = 0;
            uint32_t sz = 0;
            if (r.Brush(at, sz)) rep.names.emplace_back(at, sz);
        }
        rep.end = r.p;
        s.reps.push_back(std::move(rep));
    }
    s.reps_end = r.p;
    for (uint32_t k = 0; k < nch && !r.bad; k++) {
        Child c;
        c.start = r.p;
        r.Object(c.shapes, 0);
        c.end = r.p;
        s.children.push_back(std::move(c));
    }
    s.children_end = r.p;
    int32_t nb = r.I();
    r.I();
    int32_t nt = r.I();
    for (int32_t k = 0; k < nb && !r.bad; k++) {
        r.I();
        s.button_objs.push_back(r.I());
        r.U();
        r.SkipN(nt, 4);
    }
    r.SkipN(r.I(), 4);   // message lists
    r.SkipN(r.I(), 16);  // messages
    s.nanims_at = r.p;
    int32_t na = r.I();
    for (int32_t a = 0; a < na && !r.bad; a++) {
        Anim an;
        an.ncels_at = r.p;
        int32_t nc = r.I();
        for (int32_t c = 0; c < nc && !r.bad; c++) {
            Cel cel;
            cel.label = r.I();
            cel.frame = r.I();
            int32_t nbt = r.I();
            for (int32_t q = 0; q < nbt && !r.bad; q++) cel.buttons.push_back(r.I());
            r.I();
            an.cels.push_back(std::move(cel));
        }
        an.cels_end = r.p;
        an.parent = r.I();
        an.pos_at = r.p;
        an.pos = r.I();
        an.size_at = r.p + 4;
        if (r.U() != 0x1A9 && !r.bad) r.Fail("anim chunk");
        r.U();
        r.U();
        an.nframes_at = r.p;
        uint32_t nf = r.U();
        for (uint32_t f = 0; f < nf && !r.bad; f++) {
            Frame fr;
            if (!r.Need(4)) break;
            std::memcpy(fr.time, buf + r.p, 4);
            r.p += 4;
            fr.size_at = r.p + 4;
            fr.size = r.Chunk(0x1B0);
            if (!r.Need(8)) break;
            std::memcpy(fr.hdr, buf + r.p, 8);
            r.p += 8;
            fr.nitems_at = r.p;
            uint32_t ni = r.U();
            for (uint32_t q = 0; q < ni && !r.bad; q++) fr.items.push_back(r.KeyItem());
            fr.end = r.p;
            an.frames.push_back(std::move(fr));
        }
        an.end = r.p;
        s.anims.push_back(std::move(an));
    }
    s.end = r.p;
    if (r.bad) why = r.why;
    return !r.bad;
}

uint32_t CountMatrices(const std::vector<Item>& items) {
    uint32_t n = 0;
    for (const Item& it : items) n += (it.mask & 1) ? 1 : 0;
    return n;
}

size_t Fail(std::string* err, const std::string& why) {
    if (err) *err = why;
    return 0;
}

}  // namespace

size_t MaestroAddExitCard(uint8_t* buf, size_t size, size_t cap, const MaestroExitParams& prm, std::string* err) {
    if (!buf || !prm.plain_tex || !prm.lit_tex) return Fail(err, "bad arguments");
    Scan s;
    std::string why;
    if (!ScanStream(buf, size, s, why)) return Fail(err, why);
    for (const Label& l : s.labels)
        if (l.type == 2 && l.name == "exit") return Fail(err, "already has exit");
    int lab_idx[kNumLabels];
    for (int k = 0; k < kNumLabels; k++) {
        lab_idx[k] = -1;
        for (size_t i = 0; i < s.labels.size() && lab_idx[k] < 0; i++)
            if (s.labels[i].type == 2 && s.labels[i].name == kSrcLabels[k]) lab_idx[k] = int(i);
        if (lab_idx[k] < 0) return Fail(err, "opt labels missing");
    }
    const int32_t f0 = s.labels[lab_idx[0]].value, f1 = s.labels[lab_idx[kNumLabels - 1]].value;
    const Anim* root = nullptr;
    for (const Anim& a : s.anims)
        if (a.parent == -1) {
            root = &a;
            break;
        }
    if (!root) return Fail(err, "no root anim");
    const Anim& A = *root;
    const int32_t nfr = int32_t(A.frames.size());
    if (!(0 <= f0 && f0 < f1 && f1 < nfr) || A.cels.size() != A.frames.size())
        return Fail(err, "opt segment out of range");
    const int32_t len = f1 - f0 + 1;
    const int32_t nch = int32_t(s.children.size()), nrep = int32_t(s.reps.size());
    if (std::max({kCard, kLit, kMoved[0], kMoved[1]}) >= nch) return Fail(err, "few children");
    const float dx = prm.dx, dy = prm.dy;
    const int32_t new_card = nch, new_lit = nch + 1;
    auto moved = [](int32_t o) { return o == kMoved[0] || o == kMoved[1]; };

    // reps + children
    std::vector<uint8_t> new_reps, new_children;
    // The card objects must use one textured rep each; the new name must fit its string chunk.
    auto clone = [&](int32_t src, uint32_t new_rep, const char* tex) -> const char* {
        const Child& c = s.children[size_t(src)];
        std::set<uint32_t> used;
        for (size_t at : c.shapes) used.insert(Rd32(buf + at));
        if (used.size() != 1) return "card object without a single rep";
        uint32_t rep = *used.begin();
        if (rep >= uint32_t(nrep) || s.reps[rep].names.empty()) return "card rep without texture";
        const Rep& r = s.reps[rep];
        std::vector<uint8_t> rb(buf + r.start, buf + r.end);
        size_t tl = std::strlen(tex) + 1;
        for (const auto& [at, n] : r.names) {
            if (tl > n) return "texture name too long";
            uint8_t* d = rb.data() + (at - r.start);
            std::memset(d, 0, n);
            std::memcpy(d, tex, tl);
        }
        new_reps.insert(new_reps.end(), rb.begin(), rb.end());
        std::vector<uint8_t> cb(buf + c.start, buf + c.end);
        for (size_t at : c.shapes) Wr32(cb.data() + (at - c.start), new_rep);
        new_children.insert(new_children.end(), cb.begin(), cb.end());
        return nullptr;
    };
    if (const char* e = clone(kCard, uint32_t(nrep), prm.plain_tex)) return Fail(err, e);
    if (const char* e = clone(kLit, uint32_t(nrep + 1), prm.lit_tex)) return Fail(err, e);

    // OPTIONS button objects (buttons of the 'opt' cels): left out of 'exit'
    std::set<int32_t> drop;
    for (int32_t k = f0; k <= f1; k++)
        for (int32_t bi : A.cels[size_t(k)].buttons)
            if (bi >= 0 && size_t(bi) < s.button_objs.size()) drop.insert(s.button_objs[size_t(bi)]);
    drop.erase(kCard);
    drop.erase(kLit);
    drop.erase(kMoved[0]);
    drop.erase(kMoved[1]);

    State st;
    for (int32_t k = 0; k <= f0; k++) Apply(st, A.frames[size_t(k)].items);
    auto lit_it = st.find(kLit);
    if (lit_it == st.end() || !(lit_it->second.mask & 8)) return Fail(err, "lit card has no depth at opt");
    const int32_t lit_depth = int32_t(Rd32(&lit_it->second.show[4]));

    // twins in the existing frames
    std::vector<std::vector<Item>> added(static_cast<size_t>(nfr));
    for (int32_t k = 0; k < nfr; k++) {
        const auto& items = A.frames[size_t(k)].items;
        auto& ex = added[size_t(k)];
        for (const Item& it : items)
            if (it.obj == kCard) ex.push_back(Twin(it, new_card, true, dx, dy));
        if (k >= f0 && k <= f1) {
            if (k == f0) ex.push_back(ShowItem(new_lit, 0, lit_depth));
        } else {
            for (const Item& it : items)
                if (it.obj == kLit) ex.push_back(Twin(it, new_lit, true, dx, dy));
        }
    }

    // segment 'exit'
    std::vector<std::vector<Item>> seg(static_cast<size_t>(len));
    for (int32_t j = 0; j < len; j++) {
        const auto& src = A.frames[size_t(f0 + j)].items;
        auto& out = seg[size_t(j)];
        for (const Item& it : src) {
            if (drop.count(it.obj)) continue;
            if (it.obj == kLit)
                out.push_back(Twin(it, new_lit, true, dx, dy));
            else
                out.push_back(Twin(it, it.obj, moved(it.obj), dx, dy));
        }
        for (const Item& it : src)
            if (it.obj == kCard) out.push_back(Twin(it, new_card, true, dx, dy));
    }
    // its first frame: whatever still differs from the state 'opt' starts with
    State pst, cst;
    for (int32_t k = 0; k < nfr; k++) {
        Apply(cst, A.frames[size_t(k)].items);
        Apply(cst, added[size_t(k)]);
        if (k == f0) pst = cst;
    }
    Apply(cst, seg[0]);
    std::set<int32_t> keys;
    for (const auto& kv : pst) keys.insert(kv.first);
    for (const auto& kv : cst) keys.insert(kv.first);
    std::vector<Item> fix;
    for (int32_t o : keys) {
        auto pi = pst.find(o);
        Item want = pi != pst.end() ? pi->second : Item{};
        if (o == new_lit) {
            want = pst[kLit];
            if (want.mask & 1) Move(want.mtx, dx, dy);
        } else if (o == kLit) {
            want.mask |= 8;
            Wr32(&want.show[0], 0);
            Wr32(&want.show[4], uint32_t(lit_depth));
        } else if (moved(o)) {
            if (want.mask & 1) Move(want.mtx, dx, dy);
        } else if (drop.count(o)) {
            auto ci = cst.find(o);
            want = Item{};
            if (ci != cst.end() && (ci->second.mask & 8) && Rd32(&ci->second.show[0]) != 0)
                want = ShowItem(o, 0, int32_t(Rd32(&ci->second.show[4])));
        }
        auto ci = cst.find(o);
        const Item have = ci != cst.end() ? ci->second : Item{};
        Item f;
        f.obj = o;
        for (uint32_t bit : kBits)
            if ((want.mask & bit) && (!(have.mask & bit) || !SameField(want, have, bit))) {
                f.mask |= bit;
                CopyField(f, want, bit);
            }
        if (f.mask) fix.push_back(f);
    }
    seg[0].insert(seg[0].end(), fix.begin(), fix.end());

    // new bytes. The exporter's 0x1B0 / 0x1A9 sizes are the payload minus 12 per matrix item, plus 12;
    // the reader ignores them, the deltas keep that relation.
    std::vector<uint8_t> new_labels;
    for (int k = 0; k < kNumLabels; k++) {
        size_t n = std::strlen(kNewLabels[k]) + 1;
        Put32(new_labels, uint32_t(n));
        new_labels.insert(new_labels.end(), kNewLabels[k], kNewLabels[k] + n);
        Put32(new_labels, 2);
        Put32(new_labels, uint32_t(nfr + s.labels[size_t(lab_idx[k])].value - f0));
    }
    std::vector<uint8_t> new_cels;
    for (int32_t j = 0; j < len; j++) {
        int32_t lab = -1;
        for (int k = 0; k < kNumLabels; k++)
            if (A.cels[size_t(f0 + j)].label == lab_idx[k]) lab = int32_t(s.labels.size()) + k;
        Put32(new_cels, uint32_t(lab));
        Put32(new_cels, uint32_t(nfr + j));
        Put32(new_cels, 0);
        Put32(new_cels, uint32_t(-1));
    }
    struct Insert {
        size_t at;
        int order;
        std::vector<uint8_t> bytes;
    };
    std::vector<Insert> ins;
    std::vector<std::pair<size_t, uint32_t>> pat;
    int64_t frames_delta = 0, size_delta = 0;
    for (int32_t k = 0; k < nfr; k++) {
        const auto& ex = added[size_t(k)];
        if (ex.empty()) continue;
        const Frame& fr = A.frames[size_t(k)];
        std::vector<uint8_t> x;
        for (const Item& it : ex) Serialize(it, x);
        int64_t dsz = int64_t(x.size()) - 12 * int64_t(CountMatrices(ex));
        frames_delta += int64_t(x.size());
        size_delta += dsz;
        pat.emplace_back(fr.size_at, uint32_t(int64_t(fr.size) + dsz));
        pat.emplace_back(fr.nitems_at, uint32_t(fr.items.size() + ex.size()));
        ins.push_back({fr.end, 0, std::move(x)});
    }
    std::vector<uint8_t> new_frames;
    for (int32_t j = 0; j < len; j++) {
        const Frame& src = A.frames[size_t(f0 + j)];
        std::vector<uint8_t> x, xs;
        for (const Item& it : seg[size_t(j)]) Serialize(it, x);
        for (const Item& it : src.items) Serialize(it, xs);
        int64_t dsz = int64_t(x.size()) - int64_t(xs.size()) -
                      12 * (int64_t(CountMatrices(seg[size_t(j)])) - int64_t(CountMatrices(src.items)));
        size_t start = new_frames.size();
        PutF32(new_frames, float(double(nfr + j) / 60.0));
        Put32(new_frames, 0x1B0);
        Put32(new_frames, uint32_t(int64_t(src.size) + dsz));
        Put32(new_frames, kRwVersion);
        new_frames.insert(new_frames.end(), src.hdr, src.hdr + 8);
        Put32(new_frames, uint32_t(seg[size_t(j)].size()));
        new_frames.insert(new_frames.end(), x.begin(), x.end());
        size_delta += int64_t(new_frames.size() - start) - 12 * int64_t(CountMatrices(seg[size_t(j)]));
    }
    frames_delta += int64_t(new_frames.size());
    pat.emplace_back(s.nlabels_at, uint32_t(s.labels.size() + kNumLabels));
    pat.emplace_back(s.scene_size_at, Rd32(buf + s.scene_size_at) + uint32_t(new_reps.size() + new_children.size()));
    pat.emplace_back(s.nchildren_at, uint32_t(nch + 2));
    pat.emplace_back(s.nreps_at, uint32_t(nrep + 2));
    pat.emplace_back(A.ncels_at, uint32_t(nfr + len));
    pat.emplace_back(A.size_at, uint32_t(int64_t(Rd32(buf + A.size_at)) + size_delta));
    pat.emplace_back(A.nframes_at, uint32_t(nfr + len));
    ins.push_back({s.labels_end, 0, std::move(new_labels)});
    ins.push_back({s.reps_end, 0, std::move(new_reps)});
    ins.push_back({s.children_end, 0, std::move(new_children)});
    ins.push_back({A.cels_end, 0, std::move(new_cels)});
    ins.push_back({A.end, 1, std::move(new_frames)});
    // Nested anims of the two clones: copies of o1's / o33's. Every card scene has one; it re-places its
    // shape every tick, so nothing done to the shape outside the keyframes outlives a tick.
    const int32_t root_idx = int32_t(root - s.anims.data());
    std::vector<uint8_t> new_anims;
    uint32_t n_new_anims = 0;
    for (const auto& [src, dst] : {std::pair{kCard, new_card}, std::pair{kLit, new_lit}})
        for (const Anim& x : s.anims)
            if (x.parent == root_idx && x.pos == src) {
                size_t at = new_anims.size();
                new_anims.insert(new_anims.end(), buf + x.ncels_at, buf + x.end);
                Wr32(new_anims.data() + at + (x.pos_at - x.ncels_at), uint32_t(dst));
                n_new_anims++;
            }
    pat.emplace_back(s.nanims_at, uint32_t(s.anims.size() + n_new_anims));
    ins.push_back({s.end, 2, std::move(new_anims)});
    int64_t total = 0;
    for (const Insert& i : ins) total += int64_t(i.bytes.size());
    pat.emplace_back(4, uint32_t(int64_t(Rd32(buf + 4)) + total - (frames_delta - size_delta)));

    const size_t out_size = size + size_t(total);
    if (out_size > cap) return Fail(err, "buffer too small");
    std::vector<uint8_t> pb(buf, buf + size);
    for (const auto& [at, v] : pat) Wr32(pb.data() + at, v);
    std::stable_sort(ins.begin(), ins.end(), [](const Insert& a, const Insert& b) {
        return a.at != b.at ? a.at < b.at : a.order < b.order;
    });
    std::vector<uint8_t> out;
    out.reserve(out_size);
    size_t cur = 0;
    for (const Insert& i : ins) {
        out.insert(out.end(), pb.begin() + ptrdiff_t(cur), pb.begin() + ptrdiff_t(i.at));
        out.insert(out.end(), i.bytes.begin(), i.bytes.end());
        cur = i.at;
    }
    out.insert(out.end(), pb.begin() + ptrdiff_t(cur), pb.end());
    std::memcpy(buf, out.data(), out.size());
    if (err) err->clear();
    return out.size();
}

}  // namespace sh
