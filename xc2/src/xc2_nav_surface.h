// SPDX-License-Identifier: GPL-3.0-or-later
// Private to xc2_nav_mesh.cpp. All state lives on the worker, one resource at a time.
#pragma once
namespace surface {
inline bool finitePoint(NavVec3 p) { return std::abs(p.x) < 1e6f && std::abs(p.y) < 1e6f && std::abs(p.z) < 1e6f; }
using P = NavVec3;
double len(P a, P b) { return std::hypot(double(a.x) - b.x, double(a.y) - b.y, double(a.z) - b.z); }
P ler(P a, P b, double t) {
    return {float(a.x + (b.x - a.x) * t), float(a.y + (b.y - a.y) * t), float(a.z + (b.z - a.z) * t)};
}
struct Tri {
    P v[3];
    unsigned pid;
};
struct Port {
    P pos;
    int peer = -1;
};
struct Hit {
    int t = -1;
    P p{};
    double err = 1e9;
    bool ambiguous = false;
};
struct Surface {
    std::vector<Tri> tri;
    std::vector<Port> ports;
    std::unordered_map<CellKey, std::vector<int>, CellKeyHash> bins;
    std::vector<int> pred;
    std::vector<double> cost;
    std::vector<unsigned> roots;

    int root(int i) {
        while (roots[i] != i) {
            roots[i] = roots[roots[i]];
            i = roots[i];
        }
        return i;
    }
    void link(int a, int b, bool blocked) {
        if (a < 0 || b < 0 || a == b)
            return;
        if (blocked || ports[a].peer >= 0 || ports[b].peer >= 0)
            return;
        ports[a].peer = b;
        ports[b].peer = a;

        roots[root(a / 3)] = root(b / 3);
    }
    static int cell(float v) { return int(floor(v / 8)); }
    void build(const MapNavMesh &m) {
        std::vector<std::vector<int>> boundary;
        const auto &records = m.native;
        const auto &first = m.tileStart;
        for (unsigned i = 0; i < m.polys.size(); i++) {
            auto pn = m.polys[i];
            int n = pn.vert_count;
            auto v = &m.poly_verts[pn.vert_start];
            boundary.emplace_back(n, -1);
            int prev = -1, base = 0;
            for (int z = 0; z < n; z++) {
                bool good = true;
                for (int k = 1; k + 1 < n; k++) {
                    P a = v[z], b = v[(k + z) % n], c = v[(k + 1 + z) % n];
                    if (std::abs((b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x)) < 1e-6) {
                        good = false;
                        break;
                    }
                }
                if (good) {
                    base = z;
                    break;
                }
            }
            for (int k = 1; k + 1 < n; k++) {
                P a = v[base], b = v[(k + base) % n], c = v[(k + 1 + base) % n];
                if (std::abs((b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x)) < 1e-6) {
                    prev = -1;
                    continue;
                }
                int j = int(tri.size()), u = 3 * j;
                tri.push_back({{a, b, c}, i});
                roots.push_back(j);
                ports.push_back({ler(a, b, .5)});
                ports.push_back({ler(b, c, .5)});
                ports.push_back({ler(c, a, .5)});
                if (k == 1)
                    boundary[i][base] = u;
                boundary[i][(k + base) % n] = u + 1;
                if (k + 2 == n)
                    boundary[i][(k + 1 + base) % n] = u + 2;
                if (prev >= 0)
                    link(prev, u, false);
                prev = u + 2;
                for (int x = cell(std::min({a.x, b.x, c.x})); x <= cell(std::max({a.x, b.x, c.x})); x++)
                    for (int z = cell(std::min({a.z, b.z, c.z})); z <= cell(std::max({a.z, b.z, c.z})); z++)
                        bins[{x, z}].push_back(j);
            }
        }
        auto end = [&](NativeEdge e, int k) {
            auto p = m.polys[e.pid];
            return m.poly_verts[p.vert_start + (e.index + k) % p.vert_count];
        };
        for (auto &list : records)
            for (auto a : list) {
                unsigned type = a.flag >> 12, dir = (a.flag >> 4) & 255u, tile = a.tile;
                if (type == 12) {
                    if (dir > 3)
                        continue;
                    int d[] = {1, 65536, -1, -65536};
                    tile += d[dir];
                } else if (type != 4 || dir != 0)
                    continue;
                if (!first.contains(tile))
                    continue;
                unsigned j = first.at(tile) + a.adj, k = a.flag & 15u;
                if (j <= a.pid || j >= records.size() || k >= records[j].size())
                    continue;
                auto b = records[j][k];
                if (b.tile != tile || b.local != a.adj || b.adj != a.local || b.index != k ||
                    b.flag != ((type == 12 ? 0xc000u | (((dir + 2) % 4) << 4) : 0x4000u) | a.index))
                    continue;
                double err = std::max(len(end(a, 0), end(b, 1)), len(end(a, 1), end(b, 0)));
                if (err > .01)
                    continue;
                auto p = m.polys[a.pid];
                bool shared = false;
                for (int z = 0; z < p.edge_count; z++) {
                    auto e = m.edges[p.edge_start + z];
                    if (e.to == j && !e.is_offmesh && len(e.p0, e.p1) > 1e-6 &&
                        ((len(e.p0, end(a, 0)) < .001 && len(e.p1, end(a, 1)) < .001) ||
                         (len(e.p1, end(a, 0)) < .001 && len(e.p0, end(a, 1)) < .001)))
                        shared = true;
                }
                link(boundary[a.pid][a.index], boundary[j][k], !shared);
            }
    }
    Hit snap(P p, bool vicinity = false) {
        Hit result;
        if (!finitePoint(p))
            return result;
        std::vector<Hit> hits;
        const int radius = vicinity ? 3 : 1;
        for (int x = cell(p.x) - radius; x <= cell(p.x) + radius; x++)
            for (int z = cell(p.z) - radius; z <= cell(p.z) + radius; z++) {
                auto it = bins.find({x, z});
                if (it == bins.end())
                    continue;
                for (int t : it->second) {
                    auto v = tri[t].v;
                    P a = v[0], b = v[1], c = v[2];
                    double dx = b.x - a.x, dz = b.z - a.z, ex = c.x - a.x, ez = c.z - a.z, px = p.x - a.x,
                           pz = p.z - a.z;
                    double det = dx * ez - dz * ex, u = (px * ez - pz * ex) / det, w = (dx * pz - dz * px) / det;
                    P q{};
                    if (u >= 0 && w >= 0 && u + w <= 1)
                        q = {p.x, float(a.y + u * (b.y - a.y) + w * (c.y - a.y)), p.z};
                    else {
                        double best = 1e20;
                        for (int k = 0; k < 3; k++) {
                            P s = v[k], e = v[(k + 1) % 3];
                            double X = e.x - s.x, Z = e.z - s.z;
                            double f = std::clamp(((p.x - s.x) * X + (p.z - s.z) * Z) / (X * X + Z * Z), 0., 1.);
                            P y = ler(s, e, f);
                            double h = std::hypot(p.x - y.x, p.z - y.z);
                            if (h < best) {
                                best = h;
                                q = y;
                            }
                        }
                    }
                    double d = len(p, q);
                    if (vicinity ? (d > 20 || p.y - q.y > 15 || q.y - p.y > 3.5)
                                 : (d >= 4.5 || std::abs(p.y - q.y) > 3.5 || std::hypot(p.x - q.x, p.z - q.z) > 3))
                        continue;
                    hits.push_back({t, q, d});
                    if (d < result.err)
                        result = hits.back();
                }
            }
        for (auto h : hits)
            if (h.err <= result.err + .5 && root(h.t) != root(result.t))
                result.ambiguous = true;
        return result;
    }
};

// A crossing uses the same parameter on both sides of a reciprocal portal.
// Input edges are oriented in opposite directions by the mesh.
namespace ordered {
struct Gate {
    P a, b, c, d;
};
struct Line {
    double metres = 0;
    bool truncated = false;
    std::vector<P> hud;
    bool complete = false;
};
double norm(P a, P b) {
    double x = double(a.x) - b.x, y = double(a.y) - b.y, z = double(a.z) - b.z;
    return sqrt(x * x + y * y + z * z);
}
// Minimise |prev-X|+|X-next| along a 3D edge by unfolding about its axis.
double parameter(P a, P b, P prev, P next) {
    double x = b.x - a.x, y = b.y - a.y, z = b.z - a.z, l = x * x + y * y + z * z;
    auto project = [&](P p) {
        double u = p.x - a.x, v = p.y - a.y, w = p.z - a.z;
        double t = (u * x + v * y + w * z) / l;
        u -= t * x;
        v -= t * y;
        w -= t * z;
        return std::pair(t, sqrt(u * u + v * v + w * w));
    };
    auto [s, h] = project(prev);
    auto [t, k] = project(next);
    // Keep corners slightly inside the edge, never extend beyond it.
    double margin = std::min(.15, .08 / sqrt(l));
    return std::clamp(h + k > 1e-10 ? (s * k + t * h) / (h + k) : (s + t) * .5, margin, 1. - margin);
}
Line build(P start, P goal, const std::vector<Gate> &gates, size_t budget = 960) {
    Line r;
    std::vector<P> enter{start}, leave{start};
    bool gap = false;
    for (auto g : gates) {
        double e = std::max(norm(g.a, g.d), norm(g.b, g.c));
        if (!(e <= .01 && norm(g.a, g.b) > 1e-6 && norm(g.c, g.d) > 1e-6)) {
            gap = true;
            break;
        }

        P a = ler(g.a, g.b, .5), b = ler(g.d, g.c, .5);

        enter.push_back(a);
        leave.push_back(b);
    }
    // On a broken corridor stop on the last proven face.
    if (gap)
        goal = leave.back();

    int n = int(enter.size()) - 1;
    enter.push_back(goal);
    for (int pass = 0; pass < 8; ++pass)
        for (int j = 1; j <= n; ++j) {
            int i = (pass & 1) ? n + 1 - j : j;
            auto g = gates[i - 1];
            double t = parameter(g.a, g.b, leave[i - 1], enter[i + 1]);
            enter[i] = ler(g.a, g.b, t);
            leave[i] = ler(g.d, g.c, t);
        }
    if (budget)
        r.hud.push_back(start);
    auto emit = [&](P a, P b) {
        double d = norm(a, b);
        r.metres += d;
        if (!d)
            return;
        if (r.hud.size() >= budget) {
            r.truncated = true;
            return;
        }
        int count = int(ceil(d / .65));
        if (count > budget - r.hud.size())
            r.truncated = true;
        for (int k = 1; k <= count && r.hud.size() < budget; k++) {
            P p = k == count ? b : ler(a, b, double(k) / count);
            r.hud.push_back(p);
        }
    };
    for (int i = 1; i <= n; i++) {
        emit(leave[i - 1], enter[i]);
        emit(enter[i], leave[i]);
    }
    emit(leave[n], goal);
    r.complete = !gap;
    return r;
}
} // namespace ordered
struct Planner : Surface {
    std::vector<int> touched;

    using Node = std::tuple<double, double, int>;
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> heap;
    // Single destinations use A*. Larger patrol lists resume Dijkstra from a shared start.
    // Search scratch is owned by the mesh worker. Reuse is scoped to one patrol request.
    bool reuse = false;
    ordered::Line solve(Hit a, Hit b, bool batch = false) {
        if (a.t < 0 || b.t < 0 || root(a.t) != root(b.t) || a.ambiguous || b.ambiguous)
            return {};
        if (a.t == b.t)
            return ordered::build(a.p, b.p, {});
        if (cost.empty()) {
            cost.resize(ports.size(), 1e30);
            pred.resize(ports.size());
        }
        if (!batch || !reuse) {
            for (int i : touched)
                cost[i] = 1e30;
            touched.clear();
            heap = {};
        }
        auto visit = [&](int t, P p, double base, int prev) {
            for (int k = t * 3; k < t * 3 + 3; k++) {
                auto e = ports[k];
                int j = e.peer;
                if (k == prev || j < 0)
                    continue;
                double d = base + ordered::norm(p, e.pos) + ordered::norm(e.pos, ports[j].pos);
                if (d >= cost[j])
                    continue;
                if (cost[j] == 1e30)
                    touched.push_back(j);
                cost[j] = d;
                pred[j] = prev;
                heap.emplace(d + (batch ? 0 : ordered::norm(ports[j].pos, b.p)), d, j);
            }
        };
        if (!batch || !reuse)
            visit(a.t, a.p, 0, -1);
        if (batch)
            reuse = true;
        // Resume the same shortest-path tree for all goals sharing a source.
        // The next frontier cost bounds every still-unseen arrival.
        int winner = -1;
        double bound = 1e30;
        auto consider = [&](int j) {
            double v = cost[j] + ordered::norm(ports[j].pos, b.p);
            if (v < bound || (v == bound && j < winner)) {
                bound = v;
                winner = j;
            }
        };
        if (batch)
            for (int k = 0; k < 3; k++)
                consider(3 * b.t + k);
        while (!heap.empty()) {
            if (batch && std::get<0>(heap.top()) > bound)
                break;
            auto [f, d, j] = heap.top();
            heap.pop();
            if (d != cost[j])
                continue;
            if (j / 3 == b.t) {
                consider(j);
                if (!batch)
                    break;
            }
            visit(j / 3, ports[j].pos, d, j);
        }
        if (winner >= 0) {
            int j = winner;
            std::vector<ordered::Gate> gates;
            for (int i = j; i >= 0; i = pred[i]) {
                int k = ports[i].peer;
                auto u = tri[k / 3].v, v = tri[i / 3].v;
                gates.push_back({u[k % 3], u[(k + 1) % 3], v[i % 3], v[(i + 1) % 3]});
            }
            std::reverse(gates.begin(), gates.end());
            auto line = ordered::build(a.p, b.p, gates);
            return line;
        }
        return {};
    }

    struct Action {
        int from, to;
        Hit entry;
        Stage kind;
        std::string key;
    };
    std::vector<Action> actions;
    uint32_t boundMap = 0;
    int component(Hit h) { return h.t < 0 || h.ambiguous ? -1 : root(h.t); }
    void add(P a, P b, Stage kind, const std::string &key = {}) {
        auto x = snap(a), y = snap(b);
        int u = component(x), v = component(y);
        if (u < 0 || v < 0 || u == v)
            return;
        actions.push_back({u, v, x, kind, key});
    }
    // JUMP/WARP are one-way. Validate INFO -> XFRM and both copies of the entry
    // before using the payload's destination as a component hint.
    void directed(const lvb::Bytes &b, const char *tag, Stage kind, const std::map<std::string, P> &entries) {
        size_t xf = 0, info = 0, data = 0, nx = 0, ni = 0, n = 0, base = 0;
        for (size_t i = 32; i + 32 <= b.size();) {
            size_t size = lvb::word(b, i + 4), count = lvb::word(b, i + 12);
            if (size < 32 || size > b.size() - i)
                return;
            if (!memcmp(b.data() + i, "XFRM", 4)) {
                xf = i + 32;
                nx = std::min(count, (size - 32) / 64);
            }
            if (!memcmp(b.data() + i, "INFO", 4)) {
                info = i + 32;
                ni = std::min(count, (size - 32) / 16);
            }
            if (!memcmp(b.data() + i, tag, 4) && lvb::word(b, i + 16) == 48) {
                data = i + 32;
                n = std::min(count, (size - 32) / 48);
                base = lvb::word(b, i + 20);
            }
            i += size;
        }
        for (size_t j = 0; j < n && j + base < ni; ++j) {
            size_t xi = lvb::word(b, info + (base + j) * 16 + 8);
            if (xi >= nx)
                continue;
            auto off = data + 48 * j;
            if (memcmp(b.data() + off, b.data() + xf + 64 * xi, 12) ||
                lvb::word(b, off + (kind == Stage::Jump ? 40 : 32)) != lvb::word(b, xf + 64 * xi + 48))
                continue;
            P a{}, z{};
            memcpy(&a, b.data() + off, 12);
            memcpy(&z, b.data() + off + 16, 12);
            auto matches = [&](const auto &e) { return len(e.second, a) == 0; };
            auto it = std::find_if(entries.begin(), entries.end(), matches);
            if (it != entries.end() && std::none_of(std::next(it), entries.end(), matches))
                add(a, z, kind, it->first);
        }
    }
    void bind(const MapNavMesh &m, uint32_t map) {
        if (boundMap == map)
            return;
        actions.clear();
        boundMap = map;
        if (!map)
            return;
        lvb::Bytes gmk, common, blob;
        ArchiveTable sets, skills, table;
        if (!read_archive_file("/bdat/common_gmk.bdat", gmk) || !read_archive_file("/bdat/common.bdat", common))
            return;
        auto load = [&](ArchiveTable &t, const std::string &name) {
            return t.load(gmk, name) || t.load(common, name);
        };
        if (!load(sets, "RSC_GmkSetList"))
            return;
        unsigned row = sets.count;
        for (unsigned i = 0; i < sets.count; i++)
            if (sets.number(i, "mapId") == map) {
                if (row != sets.count)
                    return;
                row = i;
            }
        if (row == sets.count)
            return;
        auto file = [&](const char *field, const char *suffix, const char *expected) {
            auto name = sets.text(row, field);
            auto db = sets.text(row, (std::string(field) + "_bdat").c_str());
            return name == m.map_res + suffix && db == expected && load(table, db) &&
                   read_archive_file("/gmk/" + name + ".lvb", blob);
        };
        auto lookup = [&](const std::string &name) {
            unsigned hit = table.count;
            for (unsigned i = 0; i < table.count; i++)
                if (table.text(i, "name") == name) {
                    if (hit != table.count)
                        return table.count;
                    hit = i;
                }
            return hit;
        };
        if (file("climbing", "_climbing", "FLD_ClimbingPOP")) {
            auto points = lvb::anchors(blob);
            for (auto &[key, a] : points) {
                if (!key.ends_with('a'))
                    continue;
                auto other = key.substr(0, key.size() - 1) + "b";
                if (!points.contains(other))
                    continue;
                auto b = points.at(other);
                auto i = lookup(key), j = lookup(other);
                if (i == table.count || j == table.count || std::hypot(a.x - b.x, a.z - b.z) > 3 ||
                    std::abs(a.y - b.y) < 1.5f)
                    continue;
                bool match = true;
                for (auto k : {"Condition", "OP_gimmickID", "OP_gimmickType", "QuestFlag", "QuestFlagMax",
                               "QuestFlagMin", "ScenarioFlagMax", "ScenarioFlagMin"})
                    if (table.number(i, k) != table.number(j, k))
                        match = false;
                if (match) {
                    add(a, b, Stage::Climb);
                    add(b, a, Stage::Climb);
                }
            }
        }
        if (!load(skills, "FLD_FieldSkillSetting"))
            return;
        auto skill = [&](const std::string &name) {
            unsigned i = lookup(name);
            return i < table.count ? table.number(i, "FSID") - skills.first : skills.count;
        };
        for (auto kind : {Stage::Jump, Stage::Warp}) {
            bool jump = kind == Stage::Jump;
            if (!file(jump ? "jump" : "warp", jump ? "_jump" : "_warp",
                      jump ? "FLD_JumpGimmick" : "FLD_WarpGimmick"))
                continue;
            auto entries = lvb::anchors(blob);
            std::erase_if(entries, [&](auto &e) { return skill(e.first) >= skills.count; });
            directed(blob, jump ? "JUMP" : "WARP", kind, entries);
        }
        if (!file("mapGimmick", "_map_gimmick", "FLD_MapGimmick"))
            return;
        auto shortcuts = lvb::anchors(blob);
        auto lm = sets.text(row, "landmark");
        if (lm != m.map_res + "_landmark" || !read_archive_file("/gmk/" + lm + ".lvb", blob))
            return;
        auto landmarks = lvb::anchors(blob);
        for (auto &[name, a] : shortcuts) {
            auto id = skill(name);
            // Shortcut skill family. A nearby bank is evidence for an approach
            // only, never a point to draw to or a claim that the bridge is open.
            if (id >= skills.count || skills.number(id, "Name") != 62)
                continue;
            auto entry = snap(a);
            int from = component(entry);
            if (from < 0)
                continue;
            std::set<int> banks;
            for (auto &[key, l] : landmarks) {
                if (len(l, a) >= 150)
                    continue;
                int c = component(snap(l));
                if (c >= 0 && c != from)
                    banks.insert(c);
            }
            std::set<int> nearby;
            for (int t = 0; t < int(tri.size()); ++t) {
                auto p = m.polys[tri[t].pid].center;
                if (std::abs(p.y - a.y) <= 3 && std::hypot(p.x - a.x, p.z - a.z) <= 20 && banks.contains(root(t)))
                    nearby.insert(root(t));
            }
            if (nearby.size() == 1)
                actions.push_back({from, *nearby.begin(), entry, Stage::Shortcut});
        }
    }
    // Reverse breadth-first search ranks possible first actions. Never return
    // a simulated landing to the HUD. Only a new player position advances a leg.
    bool route(P player, P goal, PathResult &r) {
        reuse = false;
        r.action_key.clear();
        Hit a = snap(player), b = snap(goal);
        int from = component(a), to = component(b);
        r.start_component = from;
        r.goal_component = to;
        r.start_snap = a.p;
        r.goal_snap = b.p;
        if (from < 0 || to < 0) {
            r.issue = from < 0 ? (a.ambiguous ? RouteIssue::StartAmbiguous : RouteIssue::StartOff)
                               : (b.ambiguous ? RouteIssue::GoalAmbiguous : RouteIssue::GoalOff);
            return false;
        }
        ordered::Line best;
        Stage stage = Stage::None;
        if (from == to)
            best = solve(a, b);
        else {
            std::map<int, int> remaining{{to, 0}};
            std::queue<int> open;
            open.push(to);
            while (!open.empty()) {
                int v = open.front();
                open.pop();
                for (auto &e : actions)
                    if (e.to == v && remaining.emplace(e.from, remaining.at(v) + 1).second)
                        open.push(e.from);
            }
            if (!remaining.contains(from)) {
                r.issue = RouteIssue::Disconnected;
                return false;
            }
            for (auto &e : actions) {
                if (e.from != from || !remaining.contains(e.to) || remaining.at(e.to) + 1 != remaining.at(from))
                    continue;
                auto line = solve(a, e.entry);
                if (line.complete && (!best.complete || line.metres < best.metres)) {
                    best = std::move(line);
                    stage = e.kind;
                    r.action_key = e.key;
                    r.entry = e.entry.p;
                }
            }
        }
        if (!best.complete) {
            r.issue = RouteIssue::Corridor;
            return false;
        }
        r.issue = RouteIssue::None;
        r.stage = stage;
        r.partial = stage != Stage::None;
        r.truncated = best.truncated;
        r.points = std::move(best.hud);
        r.path_len = float(best.metres);
        return true;
    }
    // Only automatic patrol targets can use a nearby observation point.
    // Never relax the player's projection, bridge components or extend a
    // ribbon into the air. Revalidate the new endpoint with strict snap().
    int observation(P player, const std::vector<P> &goals, P &point) {
        const int from = component(snap(player));
        if (from < 0) return -1;
        double best = 1e30;
        int choice = -1;
        for (int i = 0; i < int(goals.size()); ++i) {
            const auto hit = snap(goals[i], true);
            if (component(hit) != from || component(snap(hit.p)) != from) continue;
            const double cost = hit.err * 4 + len(player, hit.p);
            if (cost < best) {
                best = cost;
                point = hit.p;
                choice = i;
            }
        }
        if (choice < 0 || !solve(snap(player), snap(point)).complete) return -1;
        return choice;
    }
    int patrol(P player, const std::vector<P> &goals) {
        reuse = false;
        auto a = snap(player);
        if (component(a) < 0)
            return -1;
        double best = 1e30;
        int choice = -1;
        for (int i = 0; i < int(goals.size()); ++i) {
            auto b = snap(goals[i]);
            if (component(b) != component(a) || len(a.p, b.p) >= best)
                continue;
            auto line = solve(a, b, goals.size() >= 8);
            if (line.complete && line.metres < best) {
                best = line.metres;
                choice = i;
            }
        }
        return choice;
    }
};
} // namespace surface
