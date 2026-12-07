#include <ps1recomp/code_pointers.h>

#include <ps1recomp/mips_decoder.h>

#include <algorithm>
#include <fmt/format.h>
#include <functional>
#include <map>
#include <set>

namespace ps1recomp {

namespace {

/// A transfer that never comes back to the next instruction: `j`, `jr` (any
/// register), `b` (beq $zero,$zero / bgez $zero).
bool isUnconditional(const Instruction &i) {
  return i.id == InstrId::J || i.id == InstrId::JR ||
         (i.id == InstrId::BEQ && i.rs == 0 && i.rt == 0) ||
         (i.id == InstrId::BGEZ && i.rs == 0);
}

/// Control flow inside one existing function. After a split it must either
/// stay inside one piece or land on an entry: a crossing into the middle of
/// another piece would be a dispatch on a non-entry.
struct Edge {
  uint32_t src, dst;
  /// A switch case or a hijacked-$ra resume: never fixed by making dst an
  /// entry. Branches and `j` may be (dst becomes a shared block).
  bool strict;
  /// A branch or `j` from one existing function into the middle of another
  /// (a shared tail or epilogue). Fixed by making dst a shared block when it
  /// can be one; otherwise left alone (it cuts no new boundary).
  bool cross = false;
};

} // namespace

CodePointerScanResult findCodePointerEntries(const CodePointerScanInput &in,
                                             const std::vector<uint32_t> &funcsIn) {
  CodePointerScanResult res;
  std::vector<std::pair<uint32_t, uint32_t>> code = in.codeRanges;
  const bool wholeImage = code.empty();
  if (wholeImage)
    code.emplace_back(in.imageLo, in.imageHi);

  auto rangeOf = [&](uint32_t a) -> const std::pair<uint32_t, uint32_t> * {
    for (const auto &r : code)
      if (a >= r.first && a < r.second)
        return &r;
    return nullptr;
  };
  auto word = [&](uint32_t a) {
    uint32_t w = 0;
    return in.readWord(a, w) ? w : 0u;
  };
  auto inNoSplit = [&](uint32_t a) {
    for (const auto &r : in.noSplit)
      if (a >= r.first && a < r.second)
        return true;
    return false;
  };

  std::vector<uint32_t> funcs;
  for (uint32_t f : funcsIn)
    if ((f & 3) == 0 && rangeOf(f))
      funcs.push_back(f);
  std::sort(funcs.begin(), funcs.end());
  funcs.erase(std::unique(funcs.begin(), funcs.end()), funcs.end());
  const std::set<uint32_t> oldSet(funcs.begin(), funcs.end());
  // From here on `funcs` are the old boundaries: the functions, plus each code
  // range start, so code before a range's first function is a piece too.
  for (const auto &r : code)
    funcs.push_back(r.first);
  std::sort(funcs.begin(), funcs.end());
  funcs.erase(std::unique(funcs.begin(), funcs.end()), funcs.end());
  const std::set<uint32_t> oldBounds(funcs.begin(), funcs.end());

  // A function's words as the emitter reads them: [s, e), plus a final delay
  // slot when the last word is a transfer (main.cpp keeps it).
  auto body = [&](uint32_t s, uint32_t e) {
    std::vector<uint32_t> w;
    for (uint32_t a = s; a < e; a += 4)
      w.push_back(word(a));
    if (!w.empty() && e + 4 <= in.imageHi &&
        MipsDecoder::decode(w.back()).hasBranchDelaySlot())
      w.push_back(word(e));
    return w;
  };
  // What the jump analysis resolves in [s, e): each `jr $rx` site's targets
  // (empty: unresolved), and the in-function $ra resume points. A split must
  // leave both unchanged in every piece, or the emitter would compile the
  // piece differently from the function it came from.
  struct Resolved {
    std::map<uint32_t, std::vector<uint32_t>> jr;
    std::set<uint32_t> resume;
  };
  auto resolve = [&](uint32_t s, uint32_t e) {
    Resolved r;
    const std::vector<uint32_t> w = body(s, e);
    for (size_t k = 0; k < w.size() && s + k * 4 < e; ++k) {
      const Instruction i = MipsDecoder::decode(w[k]);
      if (i.id != InstrId::JR || i.rs == 31)
        continue;
      auto t = detectJumpTable(w, k, in.readWord, s);
      if (t.empty())
        t = detectComputedCodeJump(w, k, s);
      r.jr[s + static_cast<uint32_t>(k * 4)] = std::move(t);
    }
    for (uint32_t t : detectInternalReturnTargets(w, s))
      r.resume.insert(t);
    return r;
  };
  std::map<uint32_t, Resolved> oldResolved; // by old function

  // --- Control flow inside each existing function -------------------------
  std::vector<Edge> edges;
  std::set<uint32_t> switchLabels;
  std::vector<std::pair<uint32_t, uint32_t>> opaque; // functions with an unresolved `jr`
  for (size_t fi = 0; fi < funcs.size(); ++fi) {
    const uint32_t f = funcs[fi];
    const uint32_t rEnd = rangeOf(f)->second;
    uint32_t e = fi + 1 < funcs.size() ? std::min(funcs[fi + 1], rEnd) : rEnd;
    if (e <= f)
      continue;
    const std::vector<uint32_t> instrs = body(f, e);
    auto inside = [&](uint32_t t) { return t >= f && t < e; };
    const Resolved &rs = oldResolved[f] = resolve(f, e);

    // What runs of [f, e) when entered at f (or at a switch case / $ra resume
    // point): data after a `jr` is not walked, so it adds no edge out.
    std::set<uint32_t> live;
    {
      std::vector<uint32_t> todo{f};
      for (const auto &[pc, targets] : rs.jr)
        todo.insert(todo.end(), targets.begin(), targets.end());
      todo.insert(todo.end(), rs.resume.begin(), rs.resume.end());
      while (!todo.empty()) {
        uint32_t a = todo.back();
        todo.pop_back();
        for (; inside(a) && !live.count(a); a += 4) {
          const Instruction i = MipsDecoder::decode(instrs[(a - f) / 4]);
          if (!i.isValid())
            break;
          live.insert(a);
          if (i.category == InstrCategory::Branch)
            todo.push_back(i.branchTarget(a));
          else if (i.id == InstrId::J)
            todo.push_back(i.jumpTarget(a));
          if (isUnconditional(i)) {
            if (inside(a + 4))
              live.insert(a + 4);
            break;
          }
        }
      }
    }

    for (size_t k = 0; k < instrs.size(); ++k) {
      const uint32_t pc = f + static_cast<uint32_t>(k * 4);
      if (pc >= e)
        break;
      const Instruction i = MipsDecoder::decode(instrs[k]);
      uint32_t t;
      if (i.category == InstrCategory::Branch)
        t = i.branchTarget(pc);
      else if (i.id == InstrId::J)
        t = i.jumpTarget(pc);
      else
        continue;
      if (inside(t))
        edges.push_back({pc, t, false});
      // Out of this function into the middle of another one in this module:
      // the emitter dispatches there, so that address must be an entry.
      else if (live.count(pc) && (t & 3) == 0 && rangeOf(t) && !oldBounds.count(t))
        edges.push_back({pc, t, false, true});
    }
    // Registers this function copies $ra into (`addu/or $rx, $ra, $zero`)
    // and never writes otherwise, so a `jr` through them is always a return.
    std::set<uint8_t> raCopies, otherWrites;
    for (size_t k = 0; k < instrs.size() && f + k * 4 < e; ++k) {
      const Instruction c = MipsDecoder::decode(instrs[k]);
      if ((c.id == InstrId::ADDU || c.id == InstrId::OR) && c.rd != 0 && c.rd != 31 &&
          ((c.rs == 31 && c.rt == 0) || (c.rs == 0 && c.rt == 31)))
        raCopies.insert(c.rd);
      else
        for (uint8_t r = 1; r < 32; ++r)
          if (writesGpr(c, r))
            otherWrites.insert(r);
    }
    for (uint8_t r : otherWrites)
      raCopies.erase(r);
    for (const auto &[pc, targets] : rs.jr) {
      // An indirect jump we cannot resolve may land anywhere in here; one
      // through a copy of $ra is a return (the emitter returns when it holds
      // the entry $ra), as BATTLE 0x800E678C's `jr $t8`.
      if (targets.empty() && !raCopies.count(MipsDecoder::decode(word(pc)).rs))
        opaque.emplace_back(f, e);
      for (uint32_t t : targets)
        if (inside(t)) {
          switchLabels.insert(t);
          edges.push_back({pc, t, true});
        }
    }
    // A hijacked $ra resumes in this function: keep the resume point with the
    // `lui $ra` that sets it up (or with the entry, if that is not found).
    for (uint32_t t : rs.resume) {
      if (!inside(t))
        continue;
      bool found = false;
      for (size_t k = 0; k < instrs.size() && f + k * 4 < e; ++k) {
        const Instruction lu = MipsDecoder::decode(instrs[k]);
        if (lu.id != InstrId::LUI || lu.rt != 31)
          continue;
        for (size_t j = k + 1; j < instrs.size() && j <= k + 8; ++j) {
          const Instruction lo = MipsDecoder::decode(instrs[j]);
          if (lo.rs != 31 || lo.rt != 31)
            continue;
          const uint32_t hi = static_cast<uint32_t>(lu.imm16 & 0xFFFF) << 16;
          const uint32_t v =
              lo.id == InstrId::ADDIU ? hi + static_cast<uint32_t>(static_cast<int32_t>(lo.imm16))
              : lo.id == InstrId::ORI ? hi | (static_cast<uint32_t>(lo.imm16) & 0xFFFF)
                                      : 0;
          if (v == t) {
            edges.push_back({f + static_cast<uint32_t>(k * 4), t, true});
            found = true;
          }
          break;
        }
      }
      if (!found)
        edges.push_back({f, t, true});
    }
  }
  auto inOpaque = [&](uint32_t a) {
    for (const auto &r : opaque)
      if (a > r.first && a < r.second)
        return true;
    return false;
  };

  // --- Candidates: data words pointing into code --------------------------
  std::map<uint32_t, size_t> cands; // target -> number of data words
  for (uint32_t a = in.imageLo; a + 4 <= in.imageHi; a += 4) {
    if (!wholeImage && rangeOf(a))
      continue;
    const uint32_t w = word(a);
    if ((w & 3) || !rangeOf(w) || oldSet.count(w))
      continue;
    ++cands[w];
    ++res.pointerWords;
  }

  // Right after an unconditional transfer and its delay slot (zero padding
  // allowed), or at the start of a code range.
  auto atBoundary = [&](uint32_t t) {
    const uint32_t lo = rangeOf(t)->first;
    uint32_t k = t;
    while (k > lo && word(k - 4) == 0)
      k -= 4;
    if (k == lo)
      return true;
    k -= 4; // last non-zero word before t
    if (k + 4 < t && isUnconditional(MipsDecoder::decode(word(k))))
      return true; // its delay slot was a nop, in the zero run
    return k > lo && isUnconditional(MipsDecoder::decode(word(k - 4))) &&
           !MipsDecoder::decode(word(k)).hasBranchDelaySlot();
  };
  // Every word decodes up to the first unconditional transfer's delay slot.
  auto decodes = [&](uint32_t t) {
    const uint32_t end = rangeOf(t)->second;
    for (uint32_t a = t, n = 0; a < end && n < 1024; a += 4, ++n) {
      const Instruction i = MipsDecoder::decode(word(a));
      if (!i.isValid())
        return false;
      if (isUnconditional(i))
        return a + 4 >= end || MipsDecoder::decode(word(a + 4)).isValid();
    }
    return true;
  };

  std::set<uint32_t> accepted;
  std::map<uint32_t, std::string> rejected;
  for (const auto &[t, n] : cands) {
    (void)n;
    if (inNoSplit(t))
      rejected[t] = "inside a [[local_jumps]] body";
    else if (switchLabels.count(t))
      rejected[t] = kCodePointerSwitchCase;
    else if (inOpaque(t))
      rejected[t] = "inside a function with an unresolved indirect jump";
    else if (!atBoundary(t))
      rejected[t] = "not at a function boundary";
    else if (!decodes(t))
      rejected[t] = "does not decode as code";
    else
      accepted.insert(t);
  }

  // --- Keep every split consistent with the control flow -------------------
  // A split turns the edges that cross it into calls between pieces, which
  // the emitter makes as a dispatch to the target and a return. So an edge
  // crossing into the middle of another piece makes its target an entry too
  // (a shared block: hand-written asm shares epilogues and tails between
  // functions), unless it is a switch case or $ra resume, in which case the
  // boundaries it crosses are rejected instead.
  //
  // Calls between pieces nest on the host stack, so they must not form a
  // cycle (a loop cut in two would recurse once per iteration): any piece in
  // a cycle loses its entry. Shared blocks no other piece reaches are dropped
  // again. Entries removed by a rejection never come back, so this ends.
  std::set<uint32_t> shared, dead;
  std::vector<uint32_t> all;
  auto partition = [&] {
    all = funcs;
    all.insert(all.end(), accepted.begin(), accepted.end());
    all.insert(all.end(), shared.begin(), shared.end());
    std::sort(all.begin(), all.end());
  };
  auto owner = [&](uint32_t a) {
    auto it = std::upper_bound(all.begin(), all.end(), a);
    return it == all.begin() ? 0u : *(it - 1);
  };
  auto isEntry = [&](uint32_t a) { return std::binary_search(all.begin(), all.end(), a); };
  auto drop = [&](uint32_t b, const std::string &why) {
    if (accepted.erase(b))
      rejected[b] = why;
    if (shared.erase(b))
      dead.insert(b);
  };
  auto hasDelay = [&](uint32_t a) { return MipsDecoder::decode(word(a)).hasBranchDelaySlot(); };
  // What the emitter treats as never running on (main.cpp): `j`, `jr`,
  // `beq $zero,$zero`. After a `bgez $zero` it still emits a fall-through,
  // which never runs; where control can really go uses isUnconditional.
  auto emitterUncond = [&](uint32_t a) {
    const Instruction i = MipsDecoder::decode(word(a));
    return i.id == InstrId::J || i.id == InstrId::JR ||
           (i.id == InstrId::BEQ && i.rs == 0 && i.rt == 0);
  };
  auto canShare = [&](uint32_t a) {
    return !dead.count(a) && !switchLabels.count(a) && !inNoSplit(a) && !inOpaque(a) &&
           MipsDecoder::decode(word(a)).isValid();
  };
  std::set<uint32_t> edgeDsts;
  for (const Edge &ed : edges)
    edgeDsts.insert(ed.dst);
  // Where the piece [s, e) really runs on to when it falls off its end (0: it
  // cannot). The emitter keeps a final delay slot in the piece (main.cpp).
  auto fallTarget = [&](uint32_t s, uint32_t e) -> uint32_t {
    if (e > s && hasDelay(e - 4))
      e += 4;
    if (e >= s + 8 && isUnconditional(MipsDecoder::decode(word(e - 8))))
      return 0;
    return e;
  };

  for (bool again = true; again;) {
    again = false;
    // 1. Fix or reject crossings until none is left.
    for (bool changed = true; changed;) {
      changed = false;
      partition();
      for (const Edge &ed : edges) {
        // A switch case or $ra resume is a local label: it must stay in the
        // piece of its `jr`, even when it is some piece's entry.
        if (owner(ed.src) == owner(ed.dst) || (!ed.strict && isEntry(ed.dst)))
          continue;
        if (!ed.strict && canShare(ed.dst)) {
          shared.insert(ed.dst);
          changed = true;
          break; // re-partition before looking at more edges
        }
        if (ed.cross)
          continue; // stays a dispatch miss, as before this pass

        const uint32_t lo = std::min(ed.src, ed.dst), hi = std::max(ed.src, ed.dst);
        const std::string why = fmt::format("would cut {} 0x{:08X} -> 0x{:08X}",
                                            ed.strict ? "a switch case or $ra resume"
                                                      : "the branch",
                                            ed.src, ed.dst);
        std::vector<uint32_t> cut;
        for (uint32_t b : all)
          if (b > lo && b <= hi && !oldBounds.count(b))
            cut.push_back(b);
        for (uint32_t b : cut)
          drop(b, why);
        if (cut.empty())
          continue; // only old boundaries in between: not ours to fix
        changed = true;
        break;
      }
      if (changed)
        continue;
      // Where the emitter makes the piece before each new boundary end:
      //  - a boundary that is a delay slot stays in that piece too, which
      //    then runs on (if its transfer is conditional) at the word after
      //    it: that word must be an entry as well;
      //  - a piece ending on `jr`/`j`/`beq $0,$0` + delay slot never runs
      //    on, so a branch into that delay slot (which used to continue into
      //    the boundary) would end at it instead.
      for (uint32_t b : all) {
        if (oldBounds.count(b))
          continue;
        if (hasDelay(b - 4)) {
          const uint32_t next = b + 4;
          if (isUnconditional(MipsDecoder::decode(word(b - 4))) || isEntry(next) ||
              rangeOf(next) != rangeOf(b))
            continue;
          if (canShare(next)) {
            shared.insert(next);
          } else {
            drop(b, fmt::format("a delay slot whose piece would run on into 0x{:08X}", next));
          }
          changed = true;
          break;
        }
        if (hasDelay(b - 8) && emitterUncond(b - 8) && edgeDsts.count(b - 4)) {
          drop(b, fmt::format("a branch lands in the delay slot 0x{:08X} before it", b - 4));
          changed = true;
          break;
        }
      }
    }

    // 2. Drop shared blocks no other piece reaches any more.
    for (bool changed = true; changed;) {
      changed = false;
      partition();
      for (uint32_t s : shared) {
        // The word after a shared delay slot, which its piece runs on into.
        bool needed = isEntry(s - 4) && !oldBounds.count(s - 4) && hasDelay(s - 8) &&
                      !isUnconditional(MipsDecoder::decode(word(s - 8)));
        for (const Edge &ed : edges)
          if (ed.dst == s && owner(ed.src) != s) {
            needed = true;
            break;
          }
        if (!needed) {
          shared.erase(s);
          changed = true;
          break;
        }
      }
    }

    // 3. No cycle of calls between the pieces of one old function. Edges are
    //    the crossings plus running off a piece's end into the next.
    partition();
    std::map<uint32_t, std::set<uint32_t>> succ;
    for (const Edge &ed : edges)
      if (owner(ed.src) != owner(ed.dst))
        succ[owner(ed.src)].insert(ed.dst);
    for (size_t k = 1; k < all.size(); ++k)
      if (!oldBounds.count(all[k])) {
        const uint32_t ft = fallTarget(all[k - 1], all[k]);
        if (ft)
          succ[all[k - 1]].insert(ft);
      }
    std::map<uint32_t, int> color; // 0 new, 1 on stack, 2 done
    std::vector<uint32_t> stack, inCycle;
    std::function<void(uint32_t)> dfs = [&](uint32_t n) {
      color[n] = 1;
      stack.push_back(n);
      for (uint32_t m : succ[n]) {
        if (color[m] == 1) {
          for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
            inCycle.push_back(*it);
            if (*it == m)
              break;
          }
        } else if (color[m] == 0) {
          dfs(m);
        }
      }
      stack.pop_back();
      color[n] = 2;
    };
    for (const auto &[n, s] : succ)
      if (color[n] == 0)
        dfs(n);
    std::string loop;
    for (uint32_t n : inCycle)
      loop += fmt::format(" 0x{:08X}", n);
    for (uint32_t n : inCycle)
      if (!oldBounds.count(n)) {
        drop(n, "its piece would sit in a loop of calls between pieces:" + loop);
        again = true;
      }
    if (again)
      continue;

    // 4. Each piece must resolve its indirect jumps and $ra resumes exactly
    //    as the whole function did: the table detector looks back for the
    //    base, bound and index setup, which a split may leave in another
    //    piece. Otherwise none of that old function's splits are kept.
    for (size_t fi = 0; fi < funcs.size(); ++fi) {
      const uint32_t f = funcs[fi];
      const uint32_t rEnd = rangeOf(f)->second;
      const uint32_t e = fi + 1 < funcs.size() ? std::min(funcs[fi + 1], rEnd) : rEnd;
      std::vector<uint32_t> cuts;
      for (uint32_t b : all)
        if (b > f && b < e)
          cuts.push_back(b);
      if (cuts.empty())
        continue;
      const Resolved &want = oldResolved[f];
      std::string why;
      uint32_t s = f;
      for (size_t k = 0; k <= cuts.size() && why.empty(); ++k) {
        const uint32_t pe = k < cuts.size() ? cuts[k] : e;
        const Resolved got = resolve(s, pe);
        for (const auto &[pc, t] : got.jr) {
          auto it = want.jr.find(pc);
          if (it == want.jr.end() || it->second != t) {
            why = fmt::format("the split would change what the `jr` at 0x{:08X} resolves to", pc);
            break;
          }
        }
        std::set<uint32_t> wantRes;
        for (uint32_t t : want.resume)
          if (t >= s && t < pe)
            wantRes.insert(t);
        if (why.empty() && got.resume != wantRes)
          why = fmt::format("the split would change the $ra resume points in 0x{:08X}", s);
        s = pe;
      }
      if (why.empty())
        continue;
      for (uint32_t b : cuts)
        drop(b, why);
      again = true;
    }
  }
  std::set<uint32_t> tails = shared;

  // Cross-function targets left as they were: still a dispatch miss if run,
  // so say so in the build log.
  partition();
  for (const Edge &ed : edges) {
    if (!ed.cross || isEntry(ed.dst) || rejected.count(ed.dst))
      continue;
    const char *why = dead.count(ed.dst)           ? "dropped (call cycle or split check)"
                      : switchLabels.count(ed.dst) ? "a switch case label"
                      : inNoSplit(ed.dst)          ? "inside a [[local_jumps]] body"
                      : inOpaque(ed.dst)           ? "inside a function with an unresolved indirect jump"
                                                   : "does not decode as code";
    rejected[ed.dst] = fmt::format("branch target from 0x{:08X} in another function, "
                                   "left a dispatch miss: {}", ed.src, why);
  }

  res.entries.assign(accepted.begin(), accepted.end());
  res.tails.assign(tails.begin(), tails.end());
  for (auto &[t, why] : rejected)
    res.rejected.emplace_back(t, std::move(why));
  return res;
}

} // namespace ps1recomp
