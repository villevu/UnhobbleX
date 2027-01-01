// UnhobbleX own fluid, part 2 of 4: the collision world.
//
// The static triangles and the shapes particles can hit, in grids by size class, and the one query the simulation makes of
// them (World::deepest). It knows nothing of fluids or of PhysX objects: a scene link or a test fills it.
#pragma once
#include "ux_fluid_contract.h"
#include "ux_fluid_pool.h"
#include <vector>
#include <unordered_map>
#include <atomic>
#include <memory>
#include <xmmintrin.h>
#ifdef UX_FLUID_STATS
#include <intrin.h>
#endif

namespace ux_fluid {

// ---- collision world ---------------------------------------------------------------------------------------------------------
// Filled by the scene link (or a test). Read-only while a step runs; move dynamic shapes between steps.
struct Shape {
    enum Kind { plane,sphere,capsule,box,convex } kind; bool dynamic=false,drain=false;   // drain: NX_SF_FLUID_DRAIN, deletes what it touches
    V3 a{0,0,0},b{0,0,0};        // plane: a = normal, radius = d (n.x = d); sphere: a = centre; capsule: segment a-b; box: a = centre
    V3 axis[3]{{1,0,0},{0,1,0},{0,0,1}},half{0,0,0}; float radius=0;
    V3 speed{0,0,0},turn{0,0,0};   // a moving one's: of a, and its angular velocity (a capsule: the speed of b less that of a), as it went to where it is
    V3 speed_at(V3 p) const {
        if (kind!=capsule) return speed+cross(turn,p-a);
        const V3 ab=b-a; return speed+turn*clampf(dot(p-a,ab)/std::max(dot(ab,ab),1e-12f),0.f,1.f);
    }
};
// What a Shape::convex is: World::hulls[b.x]. The shape has the hull's own bounding box as a box would (centre a, axes, half);
// the hull's points are from that box's centre, along its axes. The planes face out, n.x = d on them.
struct Hull { std::vector<V3> verts; std::vector<uint32_t> tris; struct Face { V3 n; float d; }; std::vector<Face> faces; };
struct Contact { V3 n; float depth; bool dynamic,drain; const Shape* shape; };   // shape: null for a triangle; valid until the world changes

// UX_FLUID_STATS (tests only): counts what collision queries do and how long their two halves take. The counters are shared by
// all threads, so a build with them is far slower on several threads than without: time with /DUX_NO_STATS, count on one thread.
#ifdef UX_FLUID_STATS
struct QueryStats {                                                    // static: starts at zero
    std::atomic<uint64_t> queries,cells,hits,tests;                    // triangle queries: grid cells looked up, entries met, full tests
    std::atomic<uint64_t> calls,shape_cells,shape_items,shape_clock,tri_clock;   // every call: shape grid work, processor clock per half
    std::atomic<uint64_t> lookups,refills,alone;                       // cell cache: slots looked up, cells made from a larger one, queries left to gather alone
};
inline QueryStats& query_stats() { static QueryStats s; return s; }
#define UX_COUNT(field,n) (query_stats().field.fetch_add(n,std::memory_order_relaxed))
#define UX_CLOCK() __rdtsc()
#else
#define UX_COUNT(field,n) ((void)0)
#define UX_CLOCK() 0ull
#endif

// Boxes in a grid per size class: cell sizes 0.25, 0.5, 1 ... 512. An item goes to the finest level whose cell is at least its
// largest extent, so it lands in at most 8 cells there, and a query meets only items near it whatever the size mix (BL2 maps
// put tiny props next to huge walls; one cell size cannot serve both). Items larger than the coarsest cell are always visited.
class LevelGrid {
public:
    void clear() { for (auto& g:grid_) g.clear(); big_.clear(); used_=0; }
    void insert(uint32_t id,V3 lo,V3 hi) {
        const float ext=std::max(hi.x-lo.x,std::max(hi.y-lo.y,hi.z-lo.z)); int level=0;
        while (level<kLevels && cell(level)<ext) ++level;
        if (level==kLevels) { big_.push_back(id); return; }
        used_|=1u<<level; cells(lo,hi,cell(level),[&](uint64_t k) { grid_[level][k].push_back(id); },64);
    }
    template<class F> void query(V3 lo,V3 hi,F f) const {        // f(id) for each item in a cell the box meets (ids may repeat)
        for (int level=0;level<kLevels;++level) if (used_>>level&1) {
            const auto& g=grid_[level];
            cells(lo,hi,cell(level),[&](uint64_t k) { UX_COUNT(shape_cells,1); auto it=g.find(k); if (it!=g.end()) for (uint32_t id:it->second) { UX_COUNT(shape_items,1); f(id); } },4096);
        }
        for (uint32_t id:big_) f(id);
    }
    // Like query, but never gives up on a large box: a size class with too many cells in the box is read whole.
    template<class F> void gather(V3 lo,V3 hi,F f) const {
        for (int level=0;level<kLevels;++level) if (used_>>level&1) {
            const auto& g=grid_[level]; const float c=cell(level);
            const double count=(std::floor(hi.x/c)-std::floor(lo.x/c)+1.0)*(std::floor(hi.y/c)-std::floor(lo.y/c)+1.0)*(std::floor(hi.z/c)-std::floor(lo.z/c)+1.0);
            if (count>4096) { for (const auto& kv:g) for (uint32_t id:kv.second) f(id); continue; }
            cells(lo,hi,c,[&](uint64_t k) { auto it=g.find(k); if (it!=g.end()) for (uint32_t id:it->second) f(id); },4096);
        }
        for (uint32_t id:big_) f(id);
    }
    size_t cell_count() const { size_t n=0; for (auto& g:grid_) n+=g.size(); return n; }
    size_t big() const { return big_.size(); }
private:
    static const int kLevels=12;
    static float cell(int level) { return .25f*(float)(1<<level); }
    unsigned used_=0; std::unordered_map<uint64_t,std::vector<uint32_t>> grid_[kLevels]; std::vector<uint32_t> big_;
    static uint64_t key(int x,int y,int z) { return ((uint64_t)(uint32_t)(x+(1<<20))<<42)|((uint64_t)(uint32_t)(y+(1<<20))<<21)|(uint32_t)(z+(1<<20)); }
    // Visits the cells of a box; nothing if that is more than limit cells (a particle that moved very far). The count is in 64
    // bits: a box with one end past the integers (ifloor gives INT_MIN there) counted as negative, and visited two billion cells.
public:
    static bool within(int x0,int x1,int y0,int y1,int z0,int z1,int64_t limit) {
        const int64_t x=(int64_t)x1-x0+1,y=(int64_t)y1-y0+1,z=(int64_t)z1-z0+1;
        return x>0 && y>0 && z>0 && x<=limit && y<=limit && z<=limit && x*y*z<=limit;
    }
private:
    template<class F> static void cells(V3 lo,V3 hi,float cell,F f,int64_t limit) {
        int x0=ifloor(lo.x/cell),y0=ifloor(lo.y/cell),z0=ifloor(lo.z/cell);
        int x1=ifloor(hi.x/cell),y1=ifloor(hi.y/cell),z1=ifloor(hi.z/cell);
        if (!within(x0,x1,y0,y1,z0,z1,limit)) return;
        for (int x=x0;x<=x1;++x) for (int y=y0;y<=y1;++y) for (int z=z0;z<=z1;++z) f(key(x,y,z));
    }
};

// The static triangles' grid: the same size classes, built once into flat arrays (sorted cell keys, the ids of each cell, an
// open-addressing index over the keys). A fraction of the memory of a hash map of vectors, and faster lookups, which matters
// for a whole BL2 map (800k triangles, ~4M entries) inside a 32-bit game. Items go in one size class finer than their extent:
// up to 27 cells each, but a query meets about a fifth as many far-away triangles (Dam replay: collision 5.7 ms -> 3.3 ms).
class FlatGrid {
public:
    void clear() { keys_.clear(); starts_.clear(); ids_.clear(); index_.clear(); big_.clear(); used_=0; }
    // The whole grid from n boxes, an item's id being its place in the array; on the pool's threads when there is one, with the
    // same result. The game's frame waits for this when a level's first fluid appears, and a level of a million triangles
    // has six million entries. The items are cut into chunks and the keys into ranges: each chunk writes its entries straight
    // into the range they belong to, and each range is then sorted by itself, small enough to stay in the processor's cache.
    template<class B> void build(const B* boxes,uint32_t n,Pool* pool) {
        clear();
        const uint32_t threads=pool?pool->threads():1,chunks=threads>1?std::max<uint32_t>(1,std::min<uint32_t>(threads*4,n/4096)):1;
        auto level_of=[](const B& b) {
            const float ext=std::max(b.hi.x-b.lo.x,std::max(b.hi.y-b.lo.y,b.hi.z-b.lo.z))/2; int level=0;
            while (level<kLevels && cell(level)<ext) ++level;
            return level;
        };
        auto run=[&](uint32_t tasks,const std::function<void(uint32_t)>& f) {
            if (pool && tasks>1) pool->run(tasks,1,[&](uint32_t b,uint32_t e) { for (uint32_t t=b;t<e;++t) f(t); });
            else for (uint32_t t=0;t<tasks;++t) f(t);
        };
        std::vector<uint64_t> split;                                 // range r holds the keys from split[r-1] up to split[r]
        const uint32_t want=std::max<uint32_t>(threads>1?threads*8:1,n/16384);
        if (want>1) {                                                // chosen from a sample, so that the ranges come out even
            std::vector<uint64_t> sample;
            for (uint32_t i=0,stride=std::max<uint32_t>(1,n/4000);i<n;i+=stride) {
                const int level=level_of(boxes[i]);
                if (level<kLevels) cells(level,boxes[i].lo,boxes[i].hi,[&](uint64_t k) { sample.push_back(k); },27);
            }
            std::sort(sample.begin(),sample.end());
            for (uint32_t r=1;r<want && !sample.empty();++r) {
                const uint64_t k=sample[(size_t)r*sample.size()/want]; if (split.empty() || split.back()<k) split.push_back(k);
            }
        }
        const uint32_t ranges=(uint32_t)split.size()+1;
        struct RangeOf {                                             // consecutive keys mostly fall in the same range
            const std::vector<uint64_t>& split; uint32_t r=0; uint64_t lo=1,hi=0;
            uint32_t operator()(uint64_t k) {
                if (k>=lo && k<hi) return r;
                r=(uint32_t)(std::upper_bound(split.begin(),split.end(),k)-split.begin());
                lo=r?split[r-1]:0; hi=r<split.size()?split[r]:~0ull;
                return r;
            }
        };
        auto first_of=[&](uint32_t c) { return (uint32_t)((uint64_t)n*c/chunks); };
        std::vector<uint32_t> at((size_t)chunks*ranges,0),levels(chunks,0); std::vector<std::vector<uint32_t>> big(chunks);
        run(chunks,[&](uint32_t c) {                                 // how many entries each chunk has for each range
            std::vector<uint32_t> count(ranges,0); RangeOf range_of{split}; uint32_t used=0;
            for (uint32_t i=first_of(c),end=first_of(c+1);i<end;++i) {
                const int level=level_of(boxes[i]); if (level==kLevels) { big[c].push_back(i); continue; }
                used|=1u<<level; cells(level,boxes[i].lo,boxes[i].hi,[&](uint64_t k) { ++count[range_of(k)]; },27);
            }
            std::copy(count.begin(),count.end(),at.begin()+(size_t)c*ranges); levels[c]=used;
        });
        std::vector<uint32_t> first(ranges+1,0);                     // where each range starts, and each chunk's part of it
        for (uint32_t r=0;r<ranges;++r) {
            uint32_t to=first[r];
            for (uint32_t c=0;c<chunks;++c) { uint32_t& a=at[(size_t)c*ranges+r]; const uint32_t count=a; a=to; to+=count; }
            first[r+1]=to;
        }
        for (uint32_t c=0;c<chunks;++c) { used_|=levels[c]; big_.insert(big_.end(),big[c].begin(),big[c].end()); }
        std::unique_ptr<Entry[]> entries(new Entry[first[ranges]]); Entry* e=entries.get();
        run(chunks,[&](uint32_t c) {
            std::vector<uint32_t> to(at.begin()+(size_t)c*ranges,at.begin()+(size_t)(c+1)*ranges); RangeOf range_of{split};
            for (uint32_t i=first_of(c),end=first_of(c+1);i<end;++i) {
                const int level=level_of(boxes[i]); if (level==kLevels) continue;
                cells(level,boxes[i].lo,boxes[i].hi,[&](uint64_t k) { e[to[range_of(k)]++]=Entry{k,i}; },27);
            }
        });
        run(ranges,[&](uint32_t r) { sort_range(e+first[r],first[r+1]-first[r]); });
        tables(e,first,pool);
    }
    template<class F> void query(V3 lo,V3 hi,F f) const {
        for (int level=0;level<kLevels;++level) if (used_>>level&1)
            cells(level,lo,hi,[&](uint64_t key) {
                UX_COUNT(cells,1);
                for (uint32_t h=hash(key);;h=(h+1)&mask_) {
                    const uint32_t k=index_[h]; if (k==~0u) return;
                    if (keys_[k]==key) { UX_COUNT(hits,starts_[k+1]-starts_[k]); for (uint32_t i=starts_[k];i<starts_[k+1];++i) f(ids_[i]); return; }
                }
            },4096);
        for (uint32_t id:big_) f(id);
    }
    // Like query, but never gives up on a large box (the cell cache asks for regions far larger than a particle's box). A size
    // class with few cells in the box is looked up cell by cell; otherwise its sorted keys are read, by row or all of them.
    template<class F> void gather(V3 lo,V3 hi,F f) const {
        each_cell(lo,hi,[&](uint32_t k) { for (uint32_t i=starts_[k];i<starts_[k+1];++i) f(ids_[i]); });
        for (uint32_t id:big_) f(id);
    }
    // How many entries gather would meet (an item counts once for each of its cells in the box): cheap, nothing is read.
    size_t entries_in(V3 lo,V3 hi) const { size_t n=big_.size(); each_cell(lo,hi,[&](uint32_t k) { n+=starts_[k+1]-starts_[k]; }); return n; }
    template<class C> void each_cell(V3 lo,V3 hi,C cell_ids) const {
        for (int level=0;level<kLevels;++level) if (used_>>level&1) {
            const float c=cell(level);
            const double fx0=std::floor(lo.x/c),fy0=std::floor(lo.y/c),fz0=std::floor(lo.z/c),fx1=std::floor(hi.x/c),fy1=std::floor(hi.y/c),fz1=std::floor(hi.z/c);
            const double rows=(fx1-fx0+1)*(fy1-fy0+1),count=rows*(fz1-fz0+1);
            const uint32_t begin=level_begin_[level],end=level_begin_[level+1];
            if (count<=64) {
                cells(level,lo,hi,[&](uint64_t key) {
                    for (uint32_t h=hash(key);;h=(h+1)&mask_) { const uint32_t k=index_[h]; if (k==~0u) return; if (keys_[k]==key) { cell_ids(k); return; } }
                },64);
            } else if (rows*8<end-begin) {                            // a row of cells along z is one run of the sorted keys
                const int x0=(int)fx0,y0=(int)fy0,z0=(int)fz0,x1=(int)fx1,y1=(int)fy1,z1=(int)fz1;
                for (int x=x0;x<=x1;++x) for (int y=y0;y<=y1;++y) {
                    const uint64_t last=key(level,x,y,z1);
                    for (uint32_t k=(uint32_t)(std::lower_bound(keys_.begin()+begin,keys_.begin()+end,key(level,x,y,z0))-keys_.begin());k<end && keys_[k]<=last;++k) cell_ids(k);
                }
            } else {
                for (uint32_t k=begin;k<end;++k) {
                    const double x=(double)(int)(keys_[k]>>40&0xFFFFF)-(1<<19),y=(double)(int)(keys_[k]>>20&0xFFFFF)-(1<<19),z=(double)(int)(keys_[k]&0xFFFFF)-(1<<19);
                    if (x>=fx0 && x<=fx1 && y>=fy0 && y<=fy1 && z>=fz0 && z<=fz1) cell_ids(k);
                }
            }
        }
    }
    size_t cell_count() const { return keys_.size(); }
    size_t big() const { return big_.size(); }
    size_t entries() const { return ids_.size()+big_.size(); }
    uint64_t digest() const {                                        // tests: all of the finished grid in one number
        uint64_t h=0xCBF29CE484222325ull; auto mix=[&](uint64_t v) { h=(h^v)*0x100000001B3ull; h^=h>>29; };
        for (uint64_t k:keys_) mix(k); for (uint32_t v:starts_) mix(v); for (uint32_t v:ids_) mix(v); for (uint32_t v:index_) mix(v);
        for (uint32_t v:big_) mix(v); for (uint32_t v:level_begin_) mix(v); mix(used_); mix(mask_);
        return h;
    }
private:
    static const int kLevels=12;
    uint32_t level_begin_[kLevels+1]={};
#pragma pack(push,4)
    struct Entry { uint64_t key; uint32_t id; };                     // 12 bytes: a large level has six million while it is built
#pragma pack(pop)
    // One range of entries into order of key, and of id where keys are equal. They arrive in order of id and each pass keeps
    // the order of equals, so sorting on the key is enough; only the bits that differ inside the range are sorted on.
    static void sort_range(Entry* e,uint32_t n) {
        if (n<512) { std::sort(e,e+n,[](const Entry& a,const Entry& b) { return a.key!=b.key?a.key<b.key:a.id<b.id; }); return; }
        uint64_t differ=0; for (uint32_t i=1;i<n;++i) differ|=e[i].key^e[0].key;
        std::unique_ptr<Entry[]> other(new Entry[n]); Entry* from=e; Entry* to=other.get();
        for (int shift=0;shift<64 && differ>>shift;) {
            if (!(differ>>shift&1)) { ++shift; continue; }
            uint32_t at[256]={0};
            for (uint32_t i=0;i<n;++i) ++at[(uint8_t)(from[i].key>>shift)];
            for (uint32_t d=0,sum=0;d<256;++d) { const uint32_t count=at[d]; at[d]=sum; sum+=count; }
            for (uint32_t i=0;i<n;++i) to[at[(uint8_t)(from[i].key>>shift)]++]=from[i];
            std::swap(from,to); shift+=8;
        }
        if (from!=e) std::copy(from,from+n,e);
    }
    // The grid's arrays from its sorted entries. first: where each range of keys starts in them, and their count at the end;
    // no key is in two ranges, so the ranges can be written side by side.
    void tables(const Entry* e,const std::vector<uint32_t>& first,Pool* pool) {
        const uint32_t ranges=(uint32_t)first.size()-1,n=first[ranges];
        std::vector<uint32_t> cell(ranges+1,0);                      // the number of the first cell of each range
        auto each=[&](const std::function<void(uint32_t)>& f) {
            if (pool && ranges>1) pool->run(ranges,1,[&](uint32_t b,uint32_t end) { for (uint32_t r=b;r<end;++r) f(r); });
            else for (uint32_t r=0;r<ranges;++r) f(r);
        };
        each([&](uint32_t r) { uint32_t k=0; for (uint32_t i=first[r];i<first[r+1];++i) k+=i==first[r] || e[i].key!=e[i-1].key; cell[r+1]=k; });
        for (uint32_t r=0;r<ranges;++r) cell[r+1]+=cell[r];
        keys_.resize(cell[ranges]); starts_.resize((size_t)cell[ranges]+1); ids_.resize(n);
        each([&](uint32_t r) {
            uint32_t k=cell[r];
            for (uint32_t i=first[r];i<first[r+1];++i) {
                if (i==first[r] || e[i].key!=e[i-1].key) { keys_[k]=e[i].key; starts_[k]=i; ++k; }
                ids_[i]=e[i].id;
            }
        });
        starts_[cell[ranges]]=n;
        for (int level=0;level<=kLevels;++level)                     // keys are in order of size class first
            level_begin_[level]=(uint32_t)(std::lower_bound(keys_.begin(),keys_.end(),(uint64_t)level<<60)-keys_.begin());
        size_t size=16; while (size<keys_.size()*2) size<<=1;
        index_.assign(size,~0u); mask_=(uint32_t)size-1;
        for (uint32_t k=0,count=(uint32_t)keys_.size();k<count;++k) {  // the slots are far apart in memory: ask for each a little early
            if (k+16<count) _mm_prefetch((const char*)&index_[hash(keys_[k+16])],_MM_HINT_T0);
            uint32_t h=hash(keys_[k]); while (index_[h]!=~0u) h=(h+1)&mask_; index_[h]=k;
        }
    }
    static float cell(int level) { return .25f*(float)(1<<level); } // a larger base helps BL2's Dam a little and dense props a lot less
    // 20 bits per axis (a million cells either way of the origin) and the level in the top 4 bits.
    static uint64_t key(int level,int x,int y,int z) {
        return (uint64_t)level<<60|((uint64_t)(uint32_t)(x+(1<<19))&0xFFFFF)<<40|((uint64_t)(uint32_t)(y+(1<<19))&0xFFFFF)<<20|((uint32_t)(z+(1<<19))&0xFFFFF);
    }
    uint32_t hash(uint64_t k) const { k^=k>>29; k*=0xBF58476D1CE4E5B9ull; k^=k>>32; return (uint32_t)k&mask_; }
    template<class F> static void cells(int level,V3 lo,V3 hi,F f,int64_t limit) {
        const float c=cell(level);
        int x0=ifloor(lo.x/c),y0=ifloor(lo.y/c),z0=ifloor(lo.z/c);
        int x1=ifloor(hi.x/c),y1=ifloor(hi.y/c),z1=ifloor(hi.z/c);
        if (!LevelGrid::within(x0,x1,y0,y1,z0,z1,limit)) return;
        for (int x=x0;x<=x1;++x) for (int y=y0;y<=y1;++y) for (int z=z0;z<=z1;++z) f(key(level,x,y,z));
    }
    std::vector<uint64_t> keys_; std::vector<uint32_t> starts_,ids_,index_,big_; uint32_t mask_=0; unsigned used_=0;
};

// Candidates by cell, found once and kept. Space is cut into cubes by size class (0.125 m, doubling up to 64 m). A query box
// fits a cube of any class at least 1.1 times its longest side: it then lies inside the cube that holds its centre, grown by
// half its side (the cube's region). Whatever has bounds meeting a region is found once and stored, in ascending order of id,
// with its bounds as six bytes in 255ths of the region; every later query there reads that short run of memory, not the grids.
// A query starts two classes above the smallest cube that fits it. That cube's candidates come from the grids, which is slow
// and happens once. Where they are many, the query moves to the half-size cube around it, whose candidates are picked from
// the larger cube's without touching the grids, and once more if still crowded: open floor is answered from one large cell,
// a cluttered corner from a small one. A cube with hundreds of candidates is not kept at all, only marked, and the cubes
// inside it are filled from the grids: a finely tessellated level would otherwise fill the store with lists nobody reads.
// The grids are searched for a cube only once it has been asked for eight times, so particles that scatter through empty
// space, each alone in its cube, cost what they did without the cache. Particles crowd together, so few cells serve them all.
// find() is safe to call from a step's worker threads at once and never waits. It returns false, and the caller gathers for
// its own box, when another thread is filling the cube it needs, when the box is too large, or when the store is full. What a
// caller ends up testing is the same either way, provided it checks each candidate's exact bounds against its box: the bytes
// only ever let too many through. reset() and release() are for one thread with no query running.
class CellCache {
public:
    struct Box { V3 lo,hi; uint32_t id; };                              // what a fill gives: exact bounds
    struct Cand { uint8_t lo[3],hi[3]; uint16_t spare; uint32_t id; };
    struct Found { const Cand* first; uint32_t count; uint8_t lo[3],hi[3]; };   // the candidates, and the query box in their units
    static std::vector<Box>& boxes() { static thread_local std::vector<Box> v; return v; }
    // above: how many classes above the smallest cube that fits a query it starts.
    CellCache(uint32_t slot_bits,uint32_t cand_bits,int above) : slots_n_(1u<<slot_bits),cands_n_(1u<<cand_bits),above_(above) {}
    bool ready() const { return slots_!=nullptr; }
    bool full() const { return full_.load(std::memory_order_relaxed); }
    uint32_t cells() const { return filled_.load(std::memory_order_relaxed); }
    uint32_t candidates() const { return std::min<uint32_t>(used_.load(std::memory_order_relaxed),cands_n_); }
    void release() { slots_.reset(); arena_.reset(); }
    void begin_step() { work_.store(0,std::memory_order_relaxed); }      // a step may spend only so much on filling cells
    void reset() {
        if (!slots_) { slots_.reset(new Slot[slots_n_]); arena_.reset(new Cand[cands_n_]); }
        for (uint32_t i=0;i<slots_n_;++i) { slots_[i].key.store(0,std::memory_order_relaxed); slots_[i].start.store(kSeen,std::memory_order_relaxed); slots_[i].count.store(0,std::memory_order_relaxed); }
        used_.store(0); filled_.store(0); full_.store(false); work_.store(0);
    }
    // gather(lo,hi,list): everything whose bounds meet the box, in ascending order of id. bounds(id,lo,hi): one item's bounds.
    // crowd(lo,hi): a cheap count of what gather would have to go through, so that a hopelessly crowded cube is marked unread.
    template<class Gather,class Bounds,class Crowd> bool find(V3 lo,V3 hi,Found& out,Gather gather,Bounds bounds,Crowd crowd) {
        const float e=std::max(hi.x-lo.x,std::max(hi.y-lo.y,hi.z-lo.z))*1.1f; int lowest=0; float s=kBase;
        while (lowest<kLevels && s<e) { s*=2; ++lowest; }
        const V3 c=(lo+hi)*.5f;
        if (lowest==kLevels || !(std::fabs(c.x)<1e9f && std::fabs(c.y)<1e9f && std::fabs(c.z)<1e9f)) return false;   // too large, or not a number
        int level=std::min(lowest+above_,kLevels-1); s=kBase*(float)(1<<level);
        const Slot* slot=cell(level,s,c,nullptr,level>lowest,gather,bounds,crowd); if (!slot) return false;
        uint32_t count=slot->count.load(std::memory_order_relaxed);
        while (count>kDense && level>lowest) {                         // crowded: the half-size cube, if it is there or can be made
            const Slot* finer=cell(level-1,s*.5f,c,count==kSplit?nullptr:slot,level-1>lowest,gather,bounds,crowd);
            if (!finer) break;
            slot=finer; count=slot->count.load(std::memory_order_relaxed); --level; s*=.5f;
        }
        if (count==kSplit) return false;                               // too crowded to keep, and this box cannot go finer
        const float k=255/(2*s); const V3 o=origin(s,c);
        out.first=arena_.get()+slot->start.load(std::memory_order_relaxed); out.count=count;
        out.lo[0]=down((lo.x-o.x)*k); out.lo[1]=down((lo.y-o.y)*k); out.lo[2]=down((lo.z-o.z)*k);
        out.hi[0]=up((hi.x-o.x)*k); out.hi[1]=up((hi.y-o.y)*k); out.hi[2]=up((hi.z-o.z)*k);
        return true;
    }
private:
#ifndef UX_CELL_DENSE
#define UX_CELL_DENSE 64
#endif
#ifndef UX_CELL_KEEP
#define UX_CELL_KEEP 512
#endif
#ifndef UX_CELL_BASE
#define UX_CELL_BASE 32
#endif
    static const int kLevels=UX_CELL_BASE==8?10:UX_CELL_BASE==16?11:UX_CELL_BASE==32?12:13;
    static const uint32_t kDense=UX_CELL_DENSE,kKeep=UX_CELL_KEEP,kSplit=~0u,kProbes=64,kPending=~0u,kSeen=~0u-1;   // count kSplit: marked, not kept
#ifndef UX_CELL_ADMIT
#define UX_CELL_ADMIT 8
#endif
    static const uint32_t kAdmit=UX_CELL_ADMIT;
#ifndef UX_CELL_WORK
#define UX_CELL_WORK 40000
#endif
    static const uint32_t kWork=UX_CELL_WORK;                          // candidates gathered from the grids in one step, 256 counted for each search
    static constexpr float kBase=1.f/UX_CELL_BASE,kRange=524000.f;
    struct Slot { std::atomic<uint64_t> key; std::atomic<uint32_t> start,count; };   // key 0: free; start kSeen: only asked for so far (count: how often); kPending: being filled
    const uint32_t slots_n_,cands_n_; const int above_; std::unique_ptr<Slot[]> slots_; std::unique_ptr<Cand[]> arena_;
    std::atomic<uint32_t> used_{0},filled_{0},work_{0}; std::atomic<bool> full_{false};
    static std::vector<Cand>& staged() { static thread_local std::vector<Cand> v; return v; }
    static uint8_t down(float q) { return q>=255?255:q>0?(uint8_t)(int)q:0; }                       // floor, held to 0..255
    static uint8_t up(float q) { if (q>=255) return 255; if (!(q>0)) return 0; const int i=(int)q; return (uint8_t)(i+(q>(float)i)); }   // ceil, likewise
    static V3 origin(float s,V3 c) { return V3{(float)ifloor(c.x/s)*s-s*.5f,(float)ifloor(c.y/s)*s-s*.5f,(float)ifloor(c.z/s)*s-s*.5f}; }   // of the region
    // The cube of side s that holds c: found, or filled now from the grids (parent null) or from the cube of twice the side.
    // Null if another thread is filling it or there is no room. split: a query can go finer, so a huge list need not be kept.
    template<class Gather,class Bounds,class Crowd> const Slot* cell(int level,float s,V3 c,const Slot* parent,bool split,Gather& gather,Bounds& bounds,Crowd& crowd) {
        if (!(std::fabs(c.x)<kRange*s && std::fabs(c.y)<kRange*s && std::fabs(c.z)<kRange*s)) return nullptr;   // too far out for cubes this small
        const int ix=ifloor(c.x/s),iy=ifloor(c.y/s),iz=ifloor(c.z/s); UX_COUNT(lookups,1);
        const uint64_t key=(uint64_t)(level+1)<<60|(uint64_t)(uint32_t)(ix+(1<<19))<<40|(uint64_t)(uint32_t)(iy+(1<<19))<<20|(uint32_t)(iz+(1<<19));
        uint64_t h=key; h^=h>>29; h*=0xBF58476D1CE4E5B9ull; h^=h>>32;
        for (uint32_t at=(uint32_t)h&(slots_n_-1),probes=0;probes<kProbes;at=(at+1)&(slots_n_-1),++probes) {
            Slot& slot=slots_[at]; uint64_t k=slot.key.load(std::memory_order_acquire);
            if (k!=key) {
                if (k!=0) continue;
                if (full()) return nullptr;
                if (!slot.key.compare_exchange_strong(k,key,std::memory_order_acq_rel)) { if (k==key) return nullptr; continue; }
            }
            uint32_t state=slot.start.load(std::memory_order_acquire);
            if (state==kPending) return nullptr;
            if (state!=kSeen) return &slot;
            // Not worth a search of the grids until it has been asked for a few times, and not once this step has done its share:
            // a crowd arriving somewhere new is then spread over a few steps instead of stalling one.
            if (!parent && (slot.count.fetch_add(1,std::memory_order_relaxed)+1<kAdmit || work_.load(std::memory_order_relaxed)>kWork)) return nullptr;
            if (full() || !slot.start.compare_exchange_strong(state,kPending,std::memory_order_acq_rel)) return nullptr;
            // The slot is this thread's to fill.
            std::vector<Cand>& out=staged(); out.clear(); const V3 o=origin(s,c),end=o+V3{2*s,2*s,2*s}; const float q=255/(2*s);
            auto stage=[&](uint32_t id,V3 lo,V3 hi) {
                Cand cand; cand.spare=0; cand.id=id;
                cand.lo[0]=down((lo.x-o.x)*q); cand.lo[1]=down((lo.y-o.y)*q); cand.lo[2]=down((lo.z-o.z)*q);
                cand.hi[0]=up((hi.x-o.x)*q); cand.hi[1]=up((hi.y-o.y)*q); cand.hi[2]=up((hi.z-o.z)*q); out.push_back(cand);
            };
            if (!parent) {
                std::vector<Box>& v=boxes(); const bool crowded=split && crowd(o,end)>kKeep*8;   // an item is met in several grid cells
                if (crowded) v.clear(); else gather(o,end,v);
                work_.fetch_add((uint32_t)v.size()+256,std::memory_order_relaxed);
                if (crowded || (split && v.size()>kKeep)) { filled_.fetch_add(1,std::memory_order_relaxed); slot.count.store(kSplit,std::memory_order_relaxed); slot.start.store(0,std::memory_order_release); return &slot; }
                for (const Box& b:v) stage(b.id,b.lo,b.hi);
            }
            else {
                UX_COUNT(refills,1);
                // In the parent's units its own cube spans 63.75 to 191.25, so this half's region starts at 31.875 or 95.625 and is
                // 127.5 long. One unit of slack either side for rounding; the exact bounds then decide.
                const int px=(ix&1)?94:30,py=(iy&1)?94:30,pz=(iz&1)?94:30;
                const Cand* from=arena_.get()+parent->start.load(std::memory_order_relaxed);
                for (const Cand* p=from,*pe=from+parent->count.load(std::memory_order_relaxed);p<pe;++p) {
                    if (p->hi[0]<px || p->lo[0]>px+131 || p->hi[1]<py || p->lo[1]>py+131 || p->hi[2]<pz || p->lo[2]>pz+131) continue;
                    V3 lo,hi; bounds(p->id,lo,hi);
                    if (lo.x<=end.x && hi.x>=o.x && lo.y<=end.y && hi.y>=o.y && lo.z<=end.z && hi.z>=o.z) stage(p->id,lo,hi);
                }
            }
            const uint32_t n=(uint32_t)out.size(),start=used_.fetch_add(n,std::memory_order_relaxed);
            if (start+n>cands_n_ || filled_.fetch_add(1,std::memory_order_relaxed)>=slots_n_/2) { full_.store(true,std::memory_order_relaxed); return nullptr; }
            if (n) memcpy(arena_.get()+start,out.data(),n*sizeof(Cand));
            slot.count.store(n,std::memory_order_relaxed); slot.start.store(start,std::memory_order_release);
            return &slot;
        }
        return nullptr;
    }
};

class World {
public:
    std::vector<Shape> shapes;
    std::vector<V3> verts; std::vector<uint32_t> tris;   // static triangle soup, 3 indices per triangle
    std::vector<Hull> hulls;                             // of the convex shapes
    void clear() { shapes.clear(); hulls.clear(); verts.clear(); tris.clear(); tri_boxes_.clear(); tri_grid_.clear(); ++geometry_epoch_; touch(); }
    void build(Pool* pool=nullptr) {                     // after changing verts/tris; on the pool's threads if it is given one
        const uint32_t n=(uint32_t)(tris.size()/3); tri_boxes_.resize(n);
        auto boxes=[&](uint32_t begin,uint32_t end) {
            for (uint32_t t=begin;t<end;++t) { V3 a=verts[tris[t*3]],b=verts[tris[t*3+1]],c=verts[tris[t*3+2]]; tri_boxes_[t]={vmin(vmin(a,b),c),vmax(vmax(a,b),c)}; }
        };
        if (pool) pool->run(n,16384,boxes); else boxes(0,n);
        tri_grid_.build(tri_boxes_.data(),n,pool);
        ++geometry_epoch_;
        touch();
    }
    uint64_t geometry_epoch() const { return geometry_epoch_; }
    uint64_t motion_epoch() const { return motion_epoch_; }
    void touch() { indexed_=~size_t(0); ++motion_epoch_; ++static_epoch_; } // after moving, adding or removing shapes
    // After moving, adding or removing dynamic shapes only: the others, and their places in shapes, are as they were.
    void moved() { indexed_=~size_t(0); ++motion_epoch_; }
    // The cell cache (see CellCache), off unless asked for. With it a query tests the triangles and static shapes whose bounds
    // meet its box in ascending order of number, each once, whatever the cache holds; the plain query tests them in grid order,
    // some twice. A result can differ between the two only where the order decides it: a swept particle that crosses two
    // triangles, or two contacts of exactly the same depth.
    void set_cell_cache(bool on) { if (on==cache_on_) return; cache_on_=on; cache_.release(); moving_.release(); indexed_=~size_t(0); grid_static_=0; }
    bool cell_cache() const { return cache_on_; }
    void set_cell_cache_storing(bool on) { cache_store_=on; }       // tests: off makes every query gather for itself
    struct CacheUse { uint32_t cells,candidates,resets,moving_shapes,moving_cells; };
    CacheUse cache_use() const { return {cache_.cells(),cache_.candidates(),cache_resets_,(uint32_t)dynamic_.size(),moving_.cells()}; }
    // Before a step (one thread): indexes the shapes by their bounds if they changed. Planes are unbounded and always tested.
    void sync() {
        // A full store goes on serving what it holds for 64 steps before it starts over: emptying it at once would have a level
        // that does not fit fill it again and again, each time through the grids.
        if (cache_on_ && cache_.ready() && cache_.full() && cache_static_==static_epoch_ && ++cache_full_steps_<64) {}
        else if (cache_on_ && (!cache_.ready() || cache_.full() || cache_static_!=static_epoch_)) {
            cache_.reset(); cache_static_=static_epoch_; cache_full_steps_=0; ++cache_resets_;
        }
        if (cache_on_) { cache_.begin_step(); moving_.begin_step(); }
        if (indexed_==shapes.size()) return;
        // The plain query keeps one grid of every shape, built again whenever one moved. With the cell cache the grid holds the
        // static shapes and is built again only when they changed; the dynamic ones are a list (with a small cell cache if many).
        const bool statics=!cache_on_ || grid_static_!=static_epoch_;
        if (statics) { shape_grid_.clear(); grid_static_=static_epoch_; static_count_=0; }
        planes_.clear(); dynamic_.clear(); shape_boxes_.resize(shapes.size());
        for (uint32_t i=0;i<(uint32_t)shapes.size();++i) {
            const Shape& s=shapes[i]; Box b;
            if (s.kind!=Shape::plane && cache_on_ && !s.dynamic && !statics) continue;   // indexed, and unchanged
            switch (s.kind) {
            case Shape::plane: planes_.push_back(i); continue;
            case Shape::sphere: b={s.a-V3{s.radius,s.radius,s.radius},s.a+V3{s.radius,s.radius,s.radius}}; break;
            case Shape::capsule: b={vmin(s.a,s.b)-V3{s.radius,s.radius,s.radius},vmax(s.a,s.b)+V3{s.radius,s.radius,s.radius}}; break;
            case Shape::box: case Shape::convex: {
                V3 e{0,0,0};
                for (int k=0;k<3;++k) { const float h=k==0?s.half.x:k==1?s.half.y:s.half.z; e=e+V3{std::fabs(s.axis[k].x),std::fabs(s.axis[k].y),std::fabs(s.axis[k].z)}*h; }
                b={s.a-e,s.a+e}; break;
            }
            }
            shape_boxes_[i]=b;
            if (cache_on_ && s.dynamic) dynamic_.push_back(i); else { shape_grid_.insert(i,b.lo,b.hi); ++static_count_; }
        }
        if (dynamic_.size()>kFewDynamic) moving_.reset();             // their cells are for these poses only
        indexed_=shapes.size();
    }
    size_t cells() const { return tri_grid_.cell_count(); }
    size_t huge_triangles() const { return tri_grid_.big(); }
    uint64_t grid_digest() const { return tri_grid_.digest(); }   // tests
    size_t tri_entries() const { return tri_grid_.entries(); }
    // Deepest contact for a particle that moves from p0 to p1 and keeps radius r from every surface; false if none.
    // A segment hit on a triangle reports the point it would have passed through, so thin level geometry is not tunnelled.
    // strict (VisualConfig::strict_triangles): without it, a p1 behind a triangle's plane counts as that far inside it even where
    // it is not over the triangle, so a neighbour of the triangle it fell through (a coplanar one of the same floor) reports the
    // whole distance to its edge, tenths of a metre, as depth and lifts it off the floor; and the depths found before a sweep
    // shortened p1 are kept for the shortened one. Strict: behind the plane but past the triangle's edges is an edge contact (the
    // distance to the triangle, as in front of it), and a shortened p1 has its contacts found again at the point it stops. Strict
    // also has a p1 inside a box that p0 was outside leave through the face it came in by, not the nearest one.
    // from_inside off: a still box or convex that both p0 and p1 are inside of does not count, nor a triangle they are both behind
    // (its front is the side its winding faces, as for one_sided), and one p1 comes out through does not stop it there; and the
    // sweep stops p1 at boxes too.
    // kTouch: closer than this the way from the surface to p1 is rounding noise, not a direction, so the contact takes the face's normal.
    // A sweep stops p1 on the surface itself: on a slope 200 m from the origin some shards then got (0, 0, 1) for a normal.
    static constexpr float kTouch=1e-3f;
    bool deepest(V3 p0,V3& p1,float r,uint32_t methods,Contact& out,bool sweep=true,bool triangles=true,bool strict=false,bool one_sided=false,bool from_inside=true) const {
        bool hit=false,swept=false; out.depth=0;
        const V3 lo=vmin(p0,p1)-V3{r,r,r},hi=vmax(p0,p1)+V3{r,r,r};
        auto near_box=[&](const Box& q) { return q.lo.x<=hi.x && q.hi.x>=lo.x && q.lo.y<=hi.y && q.hi.y>=lo.y && q.lo.z<=hi.z && q.hi.z>=lo.z; };
        auto take=[&](V3 n,float s,const Shape* sh) {
            if (s<r && r-s>out.depth) { out={n,r-s,sh && sh->dynamic,sh && sh->drain,sh}; hit=true; }
        };
        // A convex hull. Inside (behind every face) a particle leaves through the face its way in crossed last, or the nearest one
        // if it started inside; outside, the contact is with the nearest point of the hull. A fast one stops where it goes in.
        auto hull=[&](const Shape& s,const Hull& h) {
            auto local=[&](V3 p) { const V3 d=p-s.a; return V3{dot(d,s.axis[0]),dot(d,s.axis[1]),dot(d,s.axis[2])}; };
            auto world=[&](V3 n) { return s.axis[0]*n.x+s.axis[1]*n.y+s.axis[2]*n.z; };
            const V3 a=local(p0); V3 b=local(p1);
            float worst=-1e30f,first=-1e30f,in=-1,out1=1; const Hull::Face *near_face=nullptr,*entry=nullptr;
            for (const Hull::Face& f:h.faces) {
                const float da=dot(f.n,a)-f.d,db=dot(f.n,b)-f.d;
                if (db>worst) { worst=db; near_face=&f; }
                first=std::max(first,da);
                if (da>0 && db<0) { const float t=da/(da-db); if (t>in) { in=t; entry=&f; } }
                else if (da<=0 && db>0) out1=std::min(out1,da/(da-db));
                else if (da>0) out1=-1;                              // this face is never crossed: the hull is missed
            }
            if (!near_face || (!from_inside && !s.dynamic && first<=0 && worst<=0)) return;
            if (sweep && entry && worst>0 && in<out1) { take(world(entry->n),0,&s); if (hit) { p1=p0+(p1-p0)*in; swept=true; } return; }   // through and out again
            if (worst>=r) return;
            if (worst<=0) { const Hull::Face& f=entry?*entry:*near_face; take(world(f.n),dot(f.n,b)-f.d,&s); return; }
            V3 best{0,0,0}; float least=1e30f;
            for (size_t t=0;t+2<h.tris.size();t+=3) {
                const V3 c=closest_on_triangle(b,h.verts[h.tris[t]],h.verts[h.tris[t+1]],h.verts[h.tris[t+2]]),d=b-c; const float l=dot(d,d);
                if (l<least) { least=l; best=d; }
            }
            const float l=std::sqrt(least); take(l>kTouch?world(best*(1/l)):world(near_face->n),l,&s);
        };
        auto test_shape=[&](const Shape& s) {
            if (!(methods&(s.dynamic?COLLIDE_DYNAMIC:COLLIDE_STATIC))) return;
            switch (s.kind) {
            case Shape::plane: take(s.a,dot(s.a,p1)-s.radius,&s); break;
            case Shape::sphere: { V3 d=p1-s.a; float l=len(d); take(l>1e-6f?d*(1/l):V3{0,0,1},l-s.radius,&s); break; }
            case Shape::capsule: {
                V3 ab=s.b-s.a; float t=clampf(dot(p1-s.a,ab)/std::max(dot(ab,ab),1e-12f),0.f,1.f);
                V3 d=p1-(s.a+ab*t); float l=len(d); take(l>1e-6f?d*(1/l):V3{0,0,1},l-s.radius,&s); break;
            }
            case Shape::convex: if (s.b.x>=0 && s.b.x<(float)hulls.size()) { hull(s,hulls[(size_t)s.b.x]); break; }   // else, its oriented box
            case Shape::box: {
                if (sweep && !from_inside) {                         // where the middle goes in, though it may be out again by p1: stop it there
                    const V3 a=p0-s.a,m=p1-p0; const float h[3]={s.half.x,s.half.y,s.half.z}; float in=-1,out1=1;
                    for (int j=0;j<3 && in<out1;++j) {
                        const float at=dot(a,s.axis[j]),by=dot(m,s.axis[j]),side=by<0?-1.f:1.f,go=side*by;   // it moves towards +side at go a step
                        if (go<1e-12f) { if (std::fabs(at)>=h[j]) in=2; continue; }
                        in=std::max(in,(-h[j]-side*at)/go); out1=std::min(out1,(h[j]-side*at)/go);
                    }
                    if (in>0 && in<out1) { p1=p0+m*in; swept=true; }
                }
                V3 d=p1-s.a,lp{dot(d,s.axis[0]),dot(d,s.axis[1]),dot(d,s.axis[2])},q{clampf(lp.x,-s.half.x,s.half.x),
                    clampf(lp.y,-s.half.y,s.half.y),clampf(lp.z,-s.half.z,s.half.z)};
                V3 o=lp-q; float l=len(o);
                if (l>kTouch) take((s.axis[0]*o.x+s.axis[1]*o.y+s.axis[2]*o.z)*(1/l),l,&s);
                else {                                               // inside: leave through the nearest face
                    if (!from_inside && !s.dynamic) {
                        const V3 d0=p0-s.a; if (std::fabs(dot(d0,s.axis[0]))<=s.half.x && std::fabs(dot(d0,s.axis[1]))<=s.half.y && std::fabs(dot(d0,s.axis[2]))<=s.half.z) break;
                    }
                    float f[3]={s.half.x-std::fabs(lp.x),s.half.y-std::fabs(lp.y),s.half.z-std::fabs(lp.z)};
                    int k=f[0]<f[1]?(f[0]<f[2]?0:2):(f[1]<f[2]?1:2); float sign=(k==0?lp.x:k==1?lp.y:lp.z)<0?-1.f:1.f;
                    if (strict) {
                        // Strict: a p1 that came in from outside leaves through the face p0's segment entered by (the slab it
                        // crossed last), however far that is. The nearest face can be one it never crossed: a box standing on
                        // a floor has its bottom face in the floor's plane, so a particle walking on the floor into its side
                        // just above that face was pushed down through the floor (2026-12-13, Borderlands 2's wiring test).
                        const V3 d0=p0-s.a; const float l0[3]={dot(d0,s.axis[0]),dot(d0,s.axis[1]),dot(d0,s.axis[2])},l1[3]={lp.x,lp.y,lp.z};
                        const float h[3]={s.half.x,s.half.y,s.half.z}; float last=-1;
                        for (int j=0;j<3;++j) {
                            const float sj=l0[j]<0?-1.f:1.f,out0=sj*l0[j]-h[j];   // how far p0 is outside this slab
                            if (out0<=0) continue;
                            const float t=out0/(sj*(l0[j]-l1[j]));               // where the segment enters it, in (0,1]
                            if (t>last) { last=t; k=j; sign=sj; f[j]=h[j]-sj*l1[j]; }
                        }
                    }
                    take(s.axis[k]*sign,-f[k],&s);
                }
                break;
            }
            }
        };
        const uint64_t clock0=UX_CLOCK(); UX_COUNT(calls,1);
        for (uint32_t i:planes_) test_shape(shapes[i]);
        if (cache_on_) {
            if (methods&COLLIDE_DYNAMIC) {
                CellCache::Found f;
                if (dynamic_.size()<=kFewDynamic || !cache_store_ || !moving_.find(lo,hi,f,[&](V3 a,V3 b,std::vector<CellCache::Box>& v) {
                        v.clear(); UX_COUNT(shape_cells,1);
                        for (uint32_t i:dynamic_) { const Box& q=shape_boxes_[i]; if (q.lo.x<=b.x && q.hi.x>=a.x && q.lo.y<=b.y && q.hi.y>=a.y && q.lo.z<=b.z && q.hi.z>=a.z) v.push_back({q.lo,q.hi,i}); }
                    },[&](uint32_t i,V3& a,V3& b) { a=shape_boxes_[i].lo; b=shape_boxes_[i].hi; },[](V3,V3) { return size_t(0); })) {
                    if (dynamic_.size()>kFewDynamic) UX_COUNT(alone,1);
                    for (uint32_t i:dynamic_) if (near_box(shape_boxes_[i])) test_shape(shapes[i]);
                } else {
                    UX_COUNT(shape_items,f.count);
                    for (const CellCache::Cand* c=f.first,*e=c+f.count;c<e;++c)
                        if (c->lo[0]<=f.hi[0] && c->hi[0]>=f.lo[0] && c->lo[1]<=f.hi[1] && c->hi[1]>=f.lo[1] && c->lo[2]<=f.hi[2] && c->hi[2]>=f.lo[2] && near_box(shape_boxes_[c->id])) test_shape(shapes[c->id]);
                }
            }
            const uint64_t clock1=UX_CLOCK(); UX_COUNT(shape_clock,clock1-clock0);
            const bool want_tris=triangles && !tris.empty();
            if (!(methods&COLLIDE_STATIC) || (!want_tris && !static_count_)) return hit;
            auto tri=[&](uint32_t t) {                               // as in the plain query below
                V3 a=verts[tris[t*3]],b=verts[tris[t*3+1]],c=verts[tris[t*3+2]];
                float u; V3 fn=cross(b-a,c-a); float fl=len(fn); if (fl<1e-12f) return; fn=fn*(1/fl);
                bool behind=false; if (!from_inside) { behind=dot(p0-a,fn)<0; if (behind && dot(p1-a,fn)<0) return; }
                else if (one_sided) { if (dot(p0-a,fn)<-r) return; } else if (dot(p0-a,fn)<0) fn=fn*-1.f;
                if (sweep && !behind && segment_hits(p0,p1,a,b,c,u)) { p1=p0+(p1-p0)*u; swept=true; }
                V3 cp=closest_on_triangle(p1,a,b,c),d=p1-cp; float l=len(d);
                if (strict && beside(d,fn,r)) { take(l>kTouch?d*(1/l):fn,l,nullptr); return; }
                take(l>kTouch && dot(d,fn)>0?d*(1/l):fn,dot(d,fn)>0?l:-l,nullptr);
            };
            auto visit=[&](uint32_t id) {                             // the exact bounds decide what is tested, in either path
                if (id&kShapeId) { const uint32_t i=id&~kShapeId; if (near_box(shape_boxes_[i])) test_shape(shapes[i]); }
                else if (want_tris && near_box(tri_boxes_[id])) { UX_COUNT(tests,1); tri(id); }
            };
            CellCache::Found f; UX_COUNT(queries,1);
            if (cache_store_ && cache_.find(lo,hi,f,[&](V3 a,V3 b,std::vector<CellCache::Box>& v) { UX_COUNT(cells,1); candidates(a,b,v); },
                    [&](uint32_t id,V3& a,V3& b) { const Box& q=id&kShapeId?shape_boxes_[id&~kShapeId]:tri_boxes_[id]; a=q.lo; b=q.hi; },
                    [&](V3 a,V3 b) { return tris.empty()?size_t(0):tri_grid_.entries_in(a,b); })) {
                UX_COUNT(hits,f.count);
                for (const CellCache::Cand* c=f.first,*e=c+f.count;c<e;++c)
                    if (c->lo[0]<=f.hi[0] && c->hi[0]>=f.lo[0] && c->lo[1]<=f.hi[1] && c->hi[1]>=f.lo[1] && c->lo[2]<=f.hi[2] && c->hi[2]>=f.lo[2]) visit(c->id);
            } else { UX_COUNT(alone,1); std::vector<CellCache::Box>& v=CellCache::boxes(); candidates(lo,hi,v); for (const CellCache::Box& q:v) visit(q.id); }
            UX_COUNT(tri_clock,UX_CLOCK()-clock1);
            return strict && swept?deepest(p0,p1,r,methods,out,false,triangles,true,one_sided,from_inside):hit;
        }
        shape_grid_.query(lo,hi,[&](uint32_t i) { if (near_box(shape_boxes_[i])) test_shape(shapes[i]); });
        const uint64_t clock1=UX_CLOCK(); UX_COUNT(shape_clock,clock1-clock0);
        if (triangles && (methods&COLLIDE_STATIC) && !tris.empty()) {
            auto test_tri=[&](uint32_t t) {
                if (!near_box(tri_boxes_[t])) return;
                UX_COUNT(tests,1);
                V3 a=verts[tris[t*3]],b=verts[tris[t*3+1]],c=verts[tris[t*3+2]];
                float u; V3 fn=cross(b-a,c-a); float fl=len(fn); if (fl<1e-12f) return; fn=fn*(1/fl);
                bool behind=false; if (!from_inside) { behind=dot(p0-a,fn)<0; if (behind && dot(p1-a,fn)<0) return; }
                else if (one_sided) { if (dot(p0-a,fn)<-r) return; } // one-sided: more than r behind its front, it passes
                else if (dot(p0-a,fn)<0) fn=fn*-1.f;                 // two-sided: face the side the particle came from
                if (sweep && !behind && segment_hits(p0,p1,a,b,c,u)) { p1=p0+(p1-p0)*u; swept=true; }   // fast particles keep swept collision
                V3 cp=closest_on_triangle(p1,a,b,c),d=p1-cp; float l=len(d);
                if (strict && beside(d,fn,r)) { take(l>kTouch?d*(1/l):fn,l,nullptr); return; }   // behind its plane, past its edges
                take(l>kTouch && dot(d,fn)>0?d*(1/l):fn,dot(d,fn)>0?l:-l,nullptr);
            };
            UX_COUNT(queries,1); tri_grid_.query(lo,hi,test_tri); UX_COUNT(tri_clock,UX_CLOCK()-clock1);
        }
        return strict && swept?deepest(p0,p1,r,methods,out,false,triangles,true,one_sided,from_inside):hit;
    }
private:
    struct Box { V3 lo,hi; };
    FlatGrid tri_grid_; LevelGrid shape_grid_; std::vector<Box> tri_boxes_,shape_boxes_; std::vector<uint32_t> planes_; size_t indexed_=~size_t(0);
    uint64_t geometry_epoch_=1,motion_epoch_=1;
    // With the cell cache only. mutable: a query fills the cache.
    static const uint32_t kShapeId=1u<<31,kFewDynamic=24;            // a candidate with kShapeId is a static shape, else a triangle
    bool cache_on_=false,cache_store_=true; std::vector<uint32_t> dynamic_;
    mutable CellCache cache_{16,19,2},moving_{13,16,4};            // 1 MB of slots and 6 MB of candidates; 128 KB and 0.8 MB
    uint64_t static_epoch_=1,grid_static_=0,cache_static_=0; uint32_t static_count_=0,cache_resets_=0,cache_full_steps_=0;
    // Every triangle and static shape whose bounds meet the box, each once, in ascending order.
    void candidates(V3 lo,V3 hi,std::vector<CellCache::Box>& v) const {
        v.clear();
        auto meets=[&](const Box& q) { return q.lo.x<=hi.x && q.hi.x>=lo.x && q.lo.y<=hi.y && q.hi.y>=lo.y && q.lo.z<=hi.z && q.hi.z>=lo.z; };
        if (!tris.empty()) tri_grid_.gather(lo,hi,[&](uint32_t t) { if (meets(tri_boxes_[t])) v.push_back({tri_boxes_[t].lo,tri_boxes_[t].hi,t}); });
        if (static_count_) shape_grid_.gather(lo,hi,[&](uint32_t i) { if (meets(shape_boxes_[i])) v.push_back({shape_boxes_[i].lo,shape_boxes_[i].hi,i|kShapeId}); });
        std::sort(v.begin(),v.end(),[](const CellCache::Box& a,const CellCache::Box& b) { return a.id<b.id; });
        v.erase(std::unique(v.begin(),v.end(),[](const CellCache::Box& a,const CellCache::Box& b) { return a.id==b.id; }),v.end());
    }
    // Strict contacts: d (p1 less its closest point on a triangle) is behind the plane (fn faces p0) and reaches sideways past an
    // edge or a corner by more than a twentieth of the radius r, so p1 is beside the triangle, not over it. The tolerance is for
    // rounding: a p1 a hair below the plane and over the triangle gets a closest point a fraction of a micrometre off (one float
    // step at a few metres), and as an edge contact d would point down and push it through the floor. Over by up to r/20, the
    // inside contact pushes out along fn by r plus at most r/20 more than the depth below the plane.
    static bool beside(V3 d,V3 fn,float r) { const float pn=dot(d,fn),side=dot(d,d)-pn*pn,e=.05f*r; return pn<=0 && side>e*e; }
    static bool segment_hits(V3 p0,V3 p1,V3 a,V3 b,V3 c,float& t) {   // Moller-Trumbore on the segment
        V3 d=p1-p0,e1=b-a,e2=c-a,p=cross(d,e2); float det=dot(e1,p); if (std::fabs(det)<1e-12f) return false;
        float inv=1/det; V3 s=p0-a; float u=dot(s,p)*inv; if (u<0||u>1) return false;
        V3 q=cross(s,e1); float v=dot(d,q)*inv; if (v<0||u+v>1) return false;
        t=dot(e2,q)*inv; return t>=0 && t<=1;
    }
    // Ericson, Real-Time Collision Detection 5.1.5, in double: a level floor can be one triangle 41 m long and 0.4 m wide (Last
    // Light's D6), and in float the products below lose the point by centimetres there - more than a particle's collision distance,
    // so particles crossing onto such a triangle got tilted contacts or none and fell through the floor.
    static V3 closest_on_triangle(V3 p,V3 a,V3 b,V3 c) {
        struct D { double x,y,z; };
        auto sub=[](V3 u,V3 v) { return D{(double)u.x-v.x,(double)u.y-v.y,(double)u.z-v.z}; };
        auto dt=[](D u,D v) { return u.x*v.x+u.y*v.y+u.z*v.z; };
        auto at=[](V3 o,D u,double s,D v,double t) { return V3{(float)(o.x+u.x*s+v.x*t),(float)(o.y+u.y*s+v.y*t),(float)(o.z+u.z*s+v.z*t)}; };
        const D ab=sub(b,a),ac=sub(c,a),ap=sub(p,a); const double d1=dt(ab,ap),d2=dt(ac,ap); if (d1<=0&&d2<=0) return a;
        const D bp=sub(p,b); const double d3=dt(ab,bp),d4=dt(ac,bp); if (d3>=0&&d4<=d3) return b;
        const double vc=d1*d4-d3*d2; if (vc<=0&&d1>=0&&d3<=0) return at(a,ab,d1/(d1-d3),ac,0);
        const D cp=sub(p,c); const double d5=dt(ab,cp),d6=dt(ac,cp); if (d6>=0&&d5<=d6) return c;
        const double vb=d5*d2-d1*d6; if (vb<=0&&d2>=0&&d6<=0) return at(a,ab,0,ac,d2/(d2-d6));
        const double va=d3*d6-d5*d4; if (va<=0&&(d4-d3)>=0&&(d5-d6)>=0) return at(b,sub(c,b),(d4-d3)/((d4-d3)+(d5-d6)),D{0,0,0},0);
        const double den=1/(va+vb+vc); return at(a,ab,vb*den,ac,vc*den);
    }
};

} // namespace ux_fluid
