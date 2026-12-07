// ps1Recomp -- PS1 Static Recompiler
// Translates MIPS I instructions to C++ code (1:1 literal translation)

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fmt/format.h>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <ps1recomp/code_pointers.h>
#include <ps1recomp/dispatch_emitter.h>
#include <ps1recomp/elf_parser.h>
#include <ps1recomp/hle_emitter.h>
#include <ps1recomp/instruction_emitter.h>
#include <ps1recomp/jump_analysis.h>
#include <ps1recomp/mips_decoder.h>
#include <ps1recomp/overlay_discriminator.h>
#include <ps1recomp/overlay_handler.h>
#include <string>
#include <toml.hpp>
#include <vector>

using namespace ps1recomp;

int main(int argc, char *argv[]) {
  if (argc < 2) {
    fmt::print("Usage: ps1Recomp <config.toml> [output_file.cpp]\n");
    return 1;
  }

  std::string config_path = argv[1];
  std::string output_path = (argc >= 3) ? argv[2] : "recompiled_out.cpp";

  try {
    const auto config = toml::parse(config_path);

    // binary path is relative to the config file ideally, but for now we assume
    // it builds from project root
    std::string elf_path = toml::find<std::string>(config, "binary", "path");
    uint32_t entry_point = std::stoul(
        toml::find<std::string>(config, "binary", "entry_point"), nullptr, 16);

    fmt::print("Loading binary: {}\n", elf_path);
    ps1recomp::ElfParser parser;
    if (!parser.load(elf_path)) {
      fmt::print(stderr, "Failed to load ELF: {}\n", parser.getError());
      return 1;
    }

    // HLE overrides: replace a function body with a named HLE stub
    // Config section: [hle_overrides]
    //   "0x801AA484" = "hle_DrawSync"   (calls ps1::psyq::hle_DrawSync)
    //   "0x801B954C" = "hle_VSync"      (calls ps1::psyq::hle_VSync)
    std::map<uint32_t, std::string> hleOverrides;
    if (config.contains("hle_overrides")) {
      const auto &tbl = toml::find(config, "hle_overrides").as_table();
      for (const auto &[key, val] : tbl) {
        uint32_t addr = std::stoul(key, nullptr, 16);
        hleOverrides[addr] = val.as_string();
      }
      fmt::print("HLE overrides: {} address(es)\n", hleOverrides.size());
    }

    // Missing functions: emit a literal C++ body for dead-code stubs
    // Config section: [missing_functions]
    //   "0x8019F848" = "recomp_dispatch(rdram, ctx, 0x8019F85C);"
    std::map<uint32_t, std::string> missingFunctions;
    if (config.contains("missing_functions")) {
      const auto &tbl = toml::find(config, "missing_functions").as_table();
      for (const auto &[key, val] : tbl) {
        uint32_t addr = std::stoul(key, nullptr, 16);
        missingFunctions[addr] = val.as_string();
      }
      fmt::print("Missing functions: {} address(es)\n", missingFunctions.size());
    }

    // HLE functions: hash-detected PsyQ stubs from ps1Analyzer Sessao 0.4
    // Config section: [[hle_functions]]
    //   address = "0x801ABCDE"
    //   hle     = true
    //   name    = "libgpu_PutDispEnv"  (the <library>_<basename> identifier)
    //
    // The recompiler skips MIPS translation for these and emits a stub that
    // calls `psyq_dispatch("<name>", ctx)` -- resolved at runtime by the PsyQ
    // registry in ps1Runtime/src/psyq/psyq_registry.cpp.
    std::map<uint32_t, std::string> hleFunctions;
    if (config.contains("hle_functions")) {
      const auto &arr =
          toml::find<std::vector<toml::value>>(config, "hle_functions");
      for (const auto &h : arr) {
        bool hle = h.contains("hle") ? toml::find<bool>(h, "hle") : false;
        if (!hle)
          continue;
        uint32_t addr =
            std::stoul(toml::find<std::string>(h, "address"), nullptr, 16);
        std::string name = toml::find<std::string>(h, "name");
        hleFunctions[addr] = name;
      }
      fmt::print("HLE functions ([[hle_functions]]): {}\n", hleFunctions.size());
    }

    // Entry hooks: [[entry_hooks]] address = "0x...", name = "<hook>".
    // The function is still translated; its body first calls
    // psyq_entry_hook("<hook>", ctx), so the runtime can observe arguments
    // (e.g. libpad PadInitDirect's buffers) without replacing the code.
    // `module = "<OVERLAY>"` hooks a function of that overlay instead (overlay
    // address ranges overlap, so the address alone doesn't name one).
    std::map<uint32_t, std::string> entryHooks;
    std::map<std::pair<std::string, uint32_t>, std::string> overlayEntryHooks;
    std::set<std::pair<std::string, uint32_t>> overlayHooked;
    if (config.contains("entry_hooks")) {
      const auto &arr = toml::find<std::vector<toml::value>>(config, "entry_hooks");
      for (const auto &h : arr) {
        uint32_t addr = std::stoul(toml::find<std::string>(h, "address"), nullptr, 16);
        if (h.contains("module"))
          overlayEntryHooks[{toml::find<std::string>(h, "module"), addr}] =
              toml::find<std::string>(h, "name");
        else
          entryHooks[addr] = toml::find<std::string>(h, "name");
      }
      fmt::print("Entry hooks ([[entry_hooks]]): {} boot, {} overlay\n", entryHooks.size(),
                 overlayEntryHooks.size());
    }
    std::set<uint32_t> hookedAddrs; // entry hooks actually emitted

    // Guarded code patches: [[patches]] module = "BOOT"|<overlay name>,
    // address, expected, replacement. Only the word being translated is
    // replaced; overlay verification keeps comparing the original bytes.
    // A mismatch with `expected`, or a patch that lands in no function,
    // fails the build.
    struct CodePatch {
      std::string module, note, flag; // flag: runtime-switched (see RuntimePatch)
      uint32_t address, expected, replacement;
      int applied = 0;
    };
    std::vector<CodePatch> codePatches;
    if (config.contains("patches")) {
      const auto &arr = toml::find<std::vector<toml::value>>(config, "patches");
      for (const auto &p : arr) {
        CodePatch cp;
        cp.module = toml::find<std::string>(p, "module");
        cp.address = std::stoul(toml::find<std::string>(p, "address"), nullptr, 16);
        cp.expected = std::stoul(toml::find<std::string>(p, "expected"), nullptr, 16);
        cp.replacement = std::stoul(toml::find<std::string>(p, "replacement"), nullptr, 16);
        cp.note = p.contains("note") ? toml::find<std::string>(p, "note") : "";
        cp.flag = p.contains("flag") ? toml::find<std::string>(p, "flag") : "";
        if (!cp.flag.empty()) {
          const Instruction a = MipsDecoder::decode(cp.expected);
          const Instruction b = MipsDecoder::decode(cp.replacement);
          if (a.category == InstrCategory::Branch || b.category == InstrCategory::Branch ||
              a.category == InstrCategory::Jump || b.category == InstrCategory::Jump) {
            fmt::print(stderr, "FATAL: flagged patch {} 0x{:08X}: branches can't be switched\n",
                       cp.module, cp.address);
            std::exit(1);
          }
        }
        codePatches.push_back(cp);
      }
      fmt::print("Code patches ([[patches]]): {}\n", codePatches.size());
    }
    auto applyPatches = [&](const std::string &module, uint32_t addr, uint32_t &word,
                            RecompFunction &fn) {
      for (auto &cp : codePatches) {
        if (cp.address != addr || cp.module != module)
          continue;
        if (word != cp.expected) {
          fmt::print(stderr,
                     "FATAL: patch {} 0x{:08X} ({}): expected 0x{:08X}, found 0x{:08X}\n",
                     module, addr, cp.note, cp.expected, word);
          std::exit(1);
        }
        if (cp.flag.empty())
          word = cp.replacement;
        else
          fn.runtimePatches.push_back({addr, cp.replacement, cp.flag});
        ++cp.applied;
      }
    };

    // [[local_jumps]]: module, entry, body_start, labels. The function at
    // `entry` is emitted from `body_start` (blocks below the entry that its
    // computed jumps enter) and `labels` become goto targets for `jr $rx`.
    struct LocalJumps {
      std::string module;
      uint32_t entry, bodyStart;
      std::vector<uint32_t> labels;
      bool used = false;
    };
    std::vector<LocalJumps> localJumps;
    if (config.contains("local_jumps")) {
      for (const auto &p : toml::find<std::vector<toml::value>>(config, "local_jumps")) {
        LocalJumps lj;
        lj.module = toml::find<std::string>(p, "module");
        lj.entry = std::stoul(toml::find<std::string>(p, "entry"), nullptr, 16);
        lj.bodyStart = std::stoul(toml::find<std::string>(p, "body_start"), nullptr, 16);
        for (const auto &l : toml::find<std::vector<std::string>>(p, "labels"))
          lj.labels.push_back(std::stoul(l, nullptr, 16));
        if (lj.bodyStart > lj.entry || ((lj.entry | lj.bodyStart) & 3)) {
          fmt::print(stderr, "FATAL: local_jumps {} 0x{:08X}: bad body_start 0x{:08X}\n",
                     lj.module, lj.entry, lj.bodyStart);
          std::exit(1);
        }
        localJumps.push_back(std::move(lj));
      }
      fmt::print("Local computed jumps ([[local_jumps]]): {}\n", localJumps.size());
    }

    std::string result_cpp = "// Generated by ps1Recomp\n";
    result_cpp += "#include <cstdint>\n";
    // The fatal path in recomp_dispatch prints a host stack, because the
    // guest RA is stale whenever the call came through a direct JAL.
    result_cpp += "#include <runtime/platform_compat.h>\n";
    result_cpp += "#include <fmt/format.h>\n";
    result_cpp += "#include <runtime/ps1_runtime_macros.h>\n";
    result_cpp += "#include <runtime/cpu_context.h>\n";
    result_cpp += "#include <runtime/gte.h>\n";
    result_cpp += "#include <runtime/bios/bios.h>\n";
    result_cpp += "#include <runtime/psyq/psyq_hle.h>\n";
    result_cpp += "#include <runtime/psyq/psyq_registry.h>\n\n";
    result_cpp += "// Forward declaration for OOB dispatch\n";
    result_cpp += "void recomp_dispatch(uint8_t* rdram, recomp_context* ctx, "
                  "uint32_t addr);\n";
    // A call into an overlay slot is resolved at run time: several overlays
    // can hold code at the same address, and recomp_dispatch checks which one
    // is resident (see recomp_overlay_lookup below).
    result_cpp += "template <uint32_t A>\n"
                  "inline void recomp_dispatch_at(uint8_t* rdram, recomp_context* ctx) "
                  "{ recomp_dispatch(rdram, ctx, A); }\n\n";

    // Overlay address ranges, known before any code is emitted so that calls
    // into them from the main binary go through dispatch instead of binding
    // to a function that happens to share the address.
    std::vector<std::pair<uint32_t, uint32_t>> ovlRanges;
    if (config.contains("overlays")) {
      for (const auto &ov :
           toml::find<std::vector<toml::value>>(config, "overlays")) {
        const auto b = static_cast<uint32_t>(toml::find<int64_t>(ov, "ram_base"));
        const auto s = static_cast<uint32_t>(toml::find<int64_t>(ov, "size"));
        ovlRanges.emplace_back(b, b + s);
      }
    }
    auto inOverlayRange = [&ovlRanges](uint32_t a) {
      for (const auto &[lo, hi] : ovlRanges)
        if (a >= lo && a < hi)
          return true;
      return false;
    };

    const auto &functions =
        toml::find<std::vector<toml::value>>(config, "functions");

    std::map<uint32_t, std::string> addr_to_name;
    std::vector<uint32_t> known_funcs;
    for (const auto &func : functions) {
      std::string name = toml::find<std::string>(func, "name");
      if (name == "main")
        name = "func_main";
      for (char &c : name)
        if (c == '.')
          c = '_';
      uint32_t addr =
          std::stoul(toml::find<std::string>(func, "address"), nullptr, 16);
      known_funcs.push_back(addr);
      addr_to_name[addr] = name;
      result_cpp +=
          fmt::format("void {}(uint8_t* rdram, recomp_context* ctx);\n", name);
    }

    // Forward-declare HLE overrides and missing functions so they are
    // visible to the dispatch table and to other functions that call them.
    for (const auto &[addr, stub] : hleOverrides) {
      if (!addr_to_name.count(addr)) {
        addr_to_name[addr] = fmt::format("func_{:08X}", addr);
        known_funcs.push_back(addr);
        result_cpp += fmt::format(
            "void func_{:08X}(uint8_t* rdram, recomp_context* ctx);\n", addr);
      }
    }
    for (const auto &[addr, body] : missingFunctions) {
      if (!addr_to_name.count(addr)) {
        addr_to_name[addr] = fmt::format("func_{:08X}", addr);
        known_funcs.push_back(addr);
        result_cpp += fmt::format(
            "void func_{:08X}(uint8_t* rdram, recomp_context* ctx);\n", addr);
      }
    }

    // Forward-declare the runtime PsyQ dispatcher once (resolution by name
    // happens at runtime via psyq_registry), and ensure each HLE'd address
    // has a translation-unit-local symbol name.
    if (!hleFunctions.empty()) {
      result_cpp += ps1recomp::emitHleForwardDecl(ps1recomp::HleStub{});
      for (const auto &[addr, hleName] : hleFunctions) {
        if (!addr_to_name.count(addr)) {
          addr_to_name[addr] = fmt::format("func_{:08X}", addr);
          known_funcs.push_back(addr);
          result_cpp += fmt::format(
              "void func_{:08X}(uint8_t* rdram, recomp_context* ctx);\n", addr);
        }
      }
    }

    // Also include stubs in known functions if they exist.
    // [[hle_functions]] takes precedence: when the same address appears in
    // both, the HLE body is emitted under func_<addr> and we must not let
    // the legacy stub overwrite the dispatch entry.
    if (config.contains("stubs")) {
      const auto &stubs = toml::find<std::vector<toml::value>>(config, "stubs");
      for (const auto &s : stubs) {
        std::string name = toml::find<std::string>(s, "name");
        if (name == "main")
          name = "func_main";
        for (char &c : name)
          if (c == '.')
            c = '_';
        uint32_t addr =
            std::stoul(toml::find<std::string>(s, "address"), nullptr, 16);
        if (hleFunctions.count(addr))
          continue;
        known_funcs.push_back(addr);
        addr_to_name[addr] = name;
        result_cpp += fmt::format(
            "void {}(uint8_t* rdram, recomp_context* ctx);\n", name);
      }
    }

    result_cpp += "\n";

    InstructionEmitter emitter;
    // While an overlay is being emitted, `curOverlayNames` maps its own
    // function starts to their names: calls within an overlay bind directly
    // (its code is resident while it runs). Everything else in an overlay
    // range goes through dispatch.
    const std::map<uint32_t, std::string> *curOverlayNames = nullptr;
    emitter.setFuncResolver([&](uint32_t addr) -> std::string {
      if (curOverlayNames) {
        auto it = curOverlayNames->find(addr);
        if (it != curOverlayNames->end())
          return it->second;
      }
      auto it = addr_to_name.find(addr);
      if (it != addr_to_name.end())
        return it->second;
      if (curOverlayNames || inOverlayRange(addr))
        return fmt::format("recomp_dispatch_at<0x{:08X}u>", addr);
      return fmt::format("func_{:08X}", addr);
    });

    const WordReader elfReader = [&parser](uint32_t addr, uint32_t &word) {
      const Section *section = parser.findSectionByAddress(addr);
      if (!section || section->data == nullptr)
        return false;
      const uint32_t off = addr - section->vaddr;
      if (off + 4 > section->size)
        return false;
      const uint8_t *ptr = section->data + off;
      word = ptr[0] | (ptr[1] << 8) | (ptr[2] << 16) | (ptr[3] << 24);
      return true;
    };

    // [[idle_loops]] address = "0x..." -- backward branches that close an
    // interrupt-driven wait loop (see InstructionEmitter::setIdleLoops).
    if (config.contains("idle_loops")) {
      std::set<uint32_t> idle;
      for (const auto &e :
           toml::find<std::vector<toml::value>>(config, "idle_loops"))
        idle.insert(static_cast<uint32_t>(
            std::stoul(toml::find<std::string>(e, "address"), nullptr, 16)));
      fmt::print("Idle loops ([[idle_loops]]): {}\n", idle.size());
      emitter.setIdleLoops(std::move(idle));
    }
    // [[pump_only]] address = "0x..." -- backward branches that yield without
    // dispatching (see InstructionEmitter::setPumpOnlyBranches).
    if (config.contains("pump_only")) {
      std::set<uint32_t> pump;
      for (const auto &e : toml::find<std::vector<toml::value>>(config, "pump_only"))
        pump.insert(static_cast<uint32_t>(
            std::stoul(toml::find<std::string>(e, "address"), nullptr, 16)));
      fmt::print("Pump-only yields ([[pump_only]]): {}\n", pump.size());
      emitter.setPumpOnlyBranches(std::move(pump));
    }

    fmt::print("Recompiling {} functions...\n", functions.size());

    // Tracks HLE addresses for which we've already emitted a body, so the
    // post-loop sweep below doesn't double-emit any entry that overlapped
    // with [[functions]].
    std::set<uint32_t> emittedHleAddrs;

    for (const auto &func : functions) {
      std::string name = toml::find<std::string>(func, "name");
      if (name == "main")
        name = "func_main";
      for (char &c : name)
        if (c == '.')
          c = '_';
      uint32_t addr =
          std::stoul(toml::find<std::string>(func, "address"), nullptr, 16);
      uint32_t size = toml::find<int64_t>(func, "size");

      // Extract instructions
      auto *section = parser.findSectionByAddress(addr);
      if (!section || section->type != SectionType::Text)
        continue;

      uint32_t offset = addr - section->vaddr;
      uint32_t num_instrs = size / 4;

      RecompFunction rfunc;
      rfunc.name = name;
      rfunc.address = addr;
      rfunc.size = size;
      rfunc.instructions.resize(num_instrs);
      rfunc.isLabelTarget.resize(num_instrs, false);

      for (uint32_t i = 0; i < num_instrs; ++i) {
        const uint8_t *ptr = section->data + offset + (i * 4);
        rfunc.instructions[i] =
            ptr[0] | (ptr[1] << 8) | (ptr[2] << 16) | (ptr[3] << 24);
        applyPatches("BOOT", addr + i * 4, rfunc.instructions[i], rfunc);

        Instruction inst = MipsDecoder::decode(rfunc.instructions[i]);
        if (inst.category == InstrCategory::Branch) {
          uint32_t pc = addr + (i * 4);
          uint32_t target = inst.branchTarget(pc);
          if (target >= addr && target < addr + size) {
            uint32_t target_idx = (target - addr) / 4;
            if (target_idx < num_instrs)
              rfunc.isLabelTarget[target_idx] = true;
          }
        } else if (inst.category == InstrCategory::Jump &&
                   (inst.id == InstrId::J || inst.id == InstrId::JAL)) {
          uint32_t pc = addr + (i * 4);
          uint32_t target = inst.jumpTarget(pc);
          if (target >= addr && target < addr + size) {
            uint32_t target_idx = (target - addr) / 4;
            if (target_idx < num_instrs)
              rfunc.isLabelTarget[target_idx] = true;
          }
          // A jal into an overlay range resolves to recomp_dispatch_at<>, so
          // it needs no stub (an empty stub made the call a silent no-op).
          if (inst.id == InstrId::JAL && !inOverlayRange(target)) {
            bool found = false;
            for (auto k : known_funcs) {
              if (k == target) {
                found = true;
                break;
              }
            }
            if (!found) {
              known_funcs.push_back(target);
              result_cpp += fmt::format(
                  "void func_{:08X}(uint8_t* rdram, recomp_context* ctx) {{ /* "
                  "STUB generated by JAL */ }}\n",
                  target);
            }
          }
        } else if (inst.id == InstrId::JR && inst.rs != 31) {
          // Jump table auto-detection
          // Try to detect the LUI+ADDIU+ADDU+LW+JR pattern and resolve
          // the table entries from the ELF binary.
          auto targets = detectJumpTable(rfunc.instructions, i, elfReader, rfunc.address);
          const char *how = "table entries detected";
          if (targets.empty()) {
            // No table in memory: the target may be computed from a code
            // address inside this function (Duff's device).
            targets = ps1recomp::detectComputedCodeJump(rfunc.instructions, i, addr);
            how = "computed in-function targets";
          }
          if (!targets.empty()) {
            JumpTableEntry jt;
            jt.jrInstrIdx = i;
            jt.targets = std::move(targets);
            fmt::print("  [jump table] func 0x{:08X}+{}: {} targets ({})\n",
                       addr, i * 4, jt.targets.size(), how);
            rfunc.jumpTables.push_back(std::move(jt));
          }
        }
      }

      // HLE function (hash-detected): delegate to extern "C" hle_<name>
      if (hleFunctions.count(addr)) {
        ps1recomp::HleStub stub{addr, name, hleFunctions[addr]};
        result_cpp += ps1recomp::emitHleStub(stub);
        result_cpp += "\n";
        emittedHleAddrs.insert(addr);
        continue;
      }

      // HLE override: emit a named stub instead of translating MIPS
      if (hleOverrides.count(addr)) {
        const std::string &stub = hleOverrides[addr];
        result_cpp += fmt::format(
            "// HLE override for 0x{:08X} (replaces MIPS translation)\n"
            "void {}(uint8_t* rdram, recomp_context* ctx) {{\n"
            "    ps1::psyq::{}(ctx);\n"
            "}}\n\n",
            addr, name, stub);
        continue;
      }

      // Missing function: emit literal body
      if (missingFunctions.count(addr)) {
        const std::string &body = missingFunctions[addr];
        result_cpp += fmt::format(
            "// Missing function stub for 0x{:08X}\n"
            "void {}(uint8_t* rdram, recomp_context* ctx) {{\n"
            "    {}\n"
            "}}\n\n",
            addr, name, body);
        continue;
      }

      // Running off the end continues in the next function when the body
      // ends exactly where a known function starts (rcos falls into rsin),
      // unless it ends in an unconditional jump plus its delay slot. A body
      // whose last word is itself a branch (delay slot in the next
      // function) is left alone.
      if (num_instrs >= 1 && addr_to_name.count(addr + size)) {
        const Instruction last = MipsDecoder::decode(rfunc.instructions[num_instrs - 1]);
        // Alignment padding (nop words) after the closing jump isn't code.
        uint32_t n = num_instrs;
        // (A nop in the closing jump's delay slot is not padding.)
        while (n > 2 && rfunc.instructions[n - 1] == 0 &&
               !MipsDecoder::decode(rfunc.instructions[n - 2]).hasBranchDelaySlot())
          --n;
        bool uncond = false;
        if (n >= 2) {
          const Instruction ctl = MipsDecoder::decode(rfunc.instructions[n - 2]);
          uncond = ctl.id == InstrId::J || ctl.id == InstrId::JR ||
                   (ctl.id == InstrId::BEQ && ctl.rs == 0 && ctl.rt == 0) ||
                   (ctl.id == InstrId::BGEZ && ctl.rs == 0);
        }
        if (!uncond && !last.hasBranchDelaySlot())
          rfunc.fallThrough = addr + size;
      }
      if (auto hk = entryHooks.find(addr); hk != entryHooks.end()) {
        rfunc.entryHook = hk->second;
        hookedAddrs.insert(addr);
      }
      result_cpp += emitter.emitFunction(rfunc);
      result_cpp += "\n";
    }

    // Entry hooks only apply to translated boot functions: one on an HLE'd,
    // overridden, overlay or non-function address would silently do nothing.
    for (const auto &[addr, hook] : entryHooks)
      if (!hookedAddrs.count(addr))
        fmt::print(stderr,
                   "WARNING: entry hook '{}' at 0x{:08X} not emitted (not a translated "
                   "boot function)\n",
                   hook, addr);

    // HLE stub bodies for [[hle_functions]] not covered by [[functions]]
    // The analyzer emits a [[hle_functions]] entry for every hash match but
    // also strips those addresses from [[functions]] (PsyQ functions don't
    // get MIPS bodies). So most HLE entries land here -- bodies are emitted
    // under the `func_<addr>` symbol the dispatch table maps to.
    for (const auto &[addr, hleName] : hleFunctions) {
      if (emittedHleAddrs.count(addr))
        continue;
      // [hle_overrides] / [missing_functions] take precedence: they emit
      // their own body under the same `func_<addr>` symbol below.
      if (hleOverrides.count(addr) || missingFunctions.count(addr))
        continue;
      std::string fname = addr_to_name.count(addr)
                              ? addr_to_name[addr]
                              : fmt::format("func_{:08X}", addr);
      ps1recomp::HleStub stub{addr, fname, hleName};
      result_cpp += ps1recomp::emitHleStub(stub);
      result_cpp += "\n";
      emittedHleAddrs.insert(addr);
    }

    // Emit stub implementations for PsyQ stubs.
    // For well-known PsyQ SDK function names, delegate to the psyq_hle layer
    // so that VSync/DrawSync/etc. have proper behaviour.
    // Unknown names fall back to a safe no-op body.
    if (config.contains("stubs")) {
      const auto &stubs = toml::find<std::vector<toml::value>>(config, "stubs");
      for (const auto &s : stubs) {
        std::string name = toml::find<std::string>(s, "name");
        for (char &c : name)
          if (c == '.')
            c = '_';
        uint32_t stubAddr =
            std::stoul(toml::find<std::string>(s, "address"), nullptr, 16);
        if (hleFunctions.count(stubAddr))
          continue;

        std::string body;
        if (name == "VSync") {
          body = "ps1::psyq::hle_VSync(ctx);";
        } else if (name == "DrawSync") {
          body = "ps1::psyq::hle_DrawSync(ctx);";
        } else if (name == "ResetGraph") {
          body = "ps1::psyq::hle_ResetGraph(ctx);";
        } else if (name == "ClearOTag") {
          body = "ps1::psyq::hle_ClearOTag(ctx);";
        } else if (name == "ClearOTagR") {
          body = "ps1::psyq::hle_ClearOTagR(ctx);";
        } else if (name == "DrawOTag") {
          body = "ps1::psyq::hle_DrawOTag(ctx);";
        } else if (name == "SetDefDispEnv") {
          body = "ps1::psyq::hle_SetDefDispEnv(ctx);";
        } else if (name == "PutDispEnv") {
          body = "ps1::psyq::hle_PutDispEnv(ctx);";
        } else if (name == "SetDefDrawEnv") {
          body = "ps1::psyq::hle_SetDefDrawEnv(ctx);";
        } else if (name == "PutDrawEnv") {
          body = "ps1::psyq::hle_PutDrawEnv(ctx);";
        } else {
          body = "/* PsyQ Stub */";
        }

        result_cpp += fmt::format(
            "void {}(uint8_t* rdram, recomp_context* ctx) {{ {} }}\n",
            name, body);
      }
    }

    // Overlay support
    // Parse [[overlays]] from config. Each overlay is a separate code segment
    // loaded from disc into RAM at a specific address. Functions are prefixed
    // with overlay name to avoid collisions when multiple overlays share RAM.
    // [overlay_dispatch] verify_resident: pick among an address's overlay
    // functions by checking RAM. Off by default for other games, whose
    // loaders may relocate or patch overlays.
    bool ovlVerify = false;
    if (config.contains("overlay_dispatch")) {
      const auto &od = toml::find(config, "overlay_dispatch");
      if (od.contains("verify_resident"))
        ovlVerify = toml::find<bool>(od, "verify_resident");
    }
    // [code_pointer_scan] enabled = false turns off finding overlay functions
    // through code pointers in the overlay's data (code_pointers.h).
    bool codePointerScan = true;
    if (config.contains("code_pointer_scan")) {
      const auto &cs = toml::find(config, "code_pointer_scan");
      if (cs.contains("enabled"))
        codePointerScan = toml::find<bool>(cs, "enabled");
    }
    struct OverlayCandidate {
      uint32_t addr = 0;
      std::string name, overlay;
      uint32_t len = 0;
      uint64_t hash = 0;
      uint32_t w0 = 0, w1 = 0, wl = 0; // first two words, last hashed word
      // Masks for the first two words: a self-modified immediate there is
      // left out of the w0/w1 compare and the hash.
      uint32_t m0 = 0xFFFFFFFFu, m1 = 0xFFFFFFFFu;
      // Words elsewhere in the overlay that must also match: set when
      // another overlay has the same bytes here (overlay_discriminator.h).
      std::vector<std::pair<uint32_t, uint32_t>> checks;
    };
    std::vector<OverlayCandidate> ovlCandidates;
    std::map<std::string, OverlayImage> ovlImages;
    OverlayHandler overlayHandler;
    if (config.contains("overlays")) {
      const auto &overlays =
          toml::find<std::vector<toml::value>>(config, "overlays");

      fmt::print("Processing {} overlay(s)...\n", overlays.size());

      for (const auto &ov : overlays) {
        std::string ovl_name = toml::find<std::string>(ov, "name");
        uint32_t ovl_ramBase =
            static_cast<uint32_t>(toml::find<int64_t>(ov, "ram_base"));
        uint32_t ovl_size =
            static_cast<uint32_t>(toml::find<int64_t>(ov, "size"));

        // Load overlay binary data
        std::string ovl_path;
        if (ov.contains("binary_path")) {
          ovl_path = toml::find<std::string>(ov, "binary_path");
        } else if (ov.contains("disc_path")) {
          ovl_path = toml::find<std::string>(ov, "disc_path");
        }

        std::vector<uint8_t> ovl_data;
        uint32_t ovl_codeOffset = 0;
        uint32_t ovl_codeSize = ovl_size;

        if (!ovl_path.empty()) {
          // Resolve path relative to config file directory
          std::filesystem::path cfgDir =
              std::filesystem::path(config_path).parent_path();
          std::filesystem::path fullPath = cfgDir / ovl_path;
          if (!std::filesystem::exists(fullPath))
            fullPath = ovl_path; // try as absolute

          std::ifstream ovlFile(fullPath, std::ios::binary);
          if (ovlFile) {
            ovlFile.seekg(0, std::ios::end);
            auto fileSize = ovlFile.tellg();
            ovlFile.seekg(0, std::ios::beg);
            ovl_data.resize(fileSize);
            ovlFile.read(reinterpret_cast<char *>(ovl_data.data()), fileSize);

            // Check for PS-X EXE header
            if (ovl_data.size() >= 2048 &&
                std::memcmp(ovl_data.data(), "PS-X EXE", 8) == 0) {
              ovl_codeOffset = 2048;
              // Read tAddr/tSize from header
              uint32_t tAddr, tSize;
              std::memcpy(&tAddr, ovl_data.data() + 24, 4);
              std::memcpy(&tSize, ovl_data.data() + 28, 4);
              ovl_ramBase = tAddr; // Use header's own address
              ovl_codeSize = tSize;
              fmt::print("  [{}] PS-X EXE: ram=0x{:08X}, code={}B\n", ovl_name,
                         ovl_ramBase, ovl_codeSize);
            }
          } else {
            fmt::print(stderr, "  Warning: Could not open overlay binary: {}\n",
                       fullPath.string());
            continue;
          }
        }

        // Get function list -- from config or scan for prologues
        std::vector<uint32_t> ovl_funcs;
        if (ov.contains("functions")) {
          auto funcs = toml::find<std::vector<int64_t>>(ov, "functions");
          for (auto f : funcs)
            ovl_funcs.push_back(static_cast<uint32_t>(f));
        } else if (!ovl_data.empty() &&
                   ovl_codeOffset + ovl_codeSize <= ovl_data.size()) {
          // Auto-detect function prologues
          const uint8_t *code = ovl_data.data() + ovl_codeOffset;
          size_t codeLen = ovl_codeSize;
          for (size_t i = 0; i + 3 < codeLen; i += 4) {
            uint32_t word = code[i] | (code[i + 1] << 8) |
                            (code[i + 2] << 16) | (code[i + 3] << 24);
            // ADDIU $sp, $sp, -N (stack frame allocation = prologue)
            uint8_t op = (word >> 26) & 0x3F;
            uint8_t rs = (word >> 21) & 0x1F;
            uint8_t rt = (word >> 16) & 0x1F;
            int16_t imm = static_cast<int16_t>(word & 0xFFFF);
            if (op == 0x09 && rs == 29 && rt == 29 && imm < 0) {
              ovl_funcs.push_back(ovl_ramBase + static_cast<uint32_t>(i));
            }
          }
          fmt::print("  [{}] Auto-detected {} functions\n", ovl_name,
                     ovl_funcs.size());
        }

        // Code ranges (optional): [[lo, hi], ...] RAM addresses. A function
        // ends at the next function or at the end of its code range, so the
        // data that follows a range isn't compiled as code.
        std::vector<std::pair<uint32_t, uint32_t>> codeRanges;
        if (ov.contains("code_ranges")) {
          for (const auto &r :
               toml::find<std::vector<std::vector<int64_t>>>(ov, "code_ranges"))
            if (r.size() == 2)
              codeRanges.emplace_back(static_cast<uint32_t>(r[0]),
                                      static_cast<uint32_t>(r[1]));
        }
        // Instructions whose immediate the game rewrites (gen_overlays.py).
        std::vector<uint32_t> smcImm;
        if (ov.contains("smc_immediates"))
          for (auto a : toml::find<std::vector<int64_t>>(ov, "smc_immediates"))
            smcImm.push_back(static_cast<uint32_t>(a));
        std::set<uint32_t> smcPlaced;
        auto rangeEnd = [&](uint32_t a) -> uint32_t {
          for (const auto &[lo, hi] : codeRanges)
            if (a >= lo && a < hi)
              return hi;
          return codeRanges.empty() ? ovl_ramBase + ovl_codeSize : 0;
        };

        std::sort(ovl_funcs.begin(), ovl_funcs.end());
        ovl_funcs.erase(std::unique(ovl_funcs.begin(), ovl_funcs.end()),
                        ovl_funcs.end());
        ovl_funcs.erase(std::remove_if(ovl_funcs.begin(), ovl_funcs.end(),
                                       [&](uint32_t a) {
                                         return (a & 3) || rangeEnd(a) == 0 ||
                                                a < ovl_ramBase ||
                                                a >= ovl_ramBase + ovl_codeSize;
                                       }),
                        ovl_funcs.end());

        // Functions reached only through pointers in the overlay's data
        // (callback / jalr tables): see code_pointers.h. Needs code_ranges
        // to tell the data apart from the code.
        if (codePointerScan && !codeRanges.empty() && !ovl_data.empty() &&
            ovl_codeOffset + ovl_codeSize <= ovl_data.size()) {
          CodePointerScanInput cps;
          cps.imageLo = ovl_ramBase;
          cps.imageHi = ovl_ramBase + ovl_codeSize;
          cps.codeRanges = codeRanges;
          cps.readWord = [&](uint32_t a, uint32_t &w) {
            if (a < ovl_ramBase || ovl_codeSize < 4 || a - ovl_ramBase > ovl_codeSize - 4)
              return false;
            const uint8_t *p = ovl_data.data() + ovl_codeOffset + (a - ovl_ramBase);
            w = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
            return true;
          };
          for (const auto &l : localJumps)
            if (l.module == ovl_name) {
              auto nx = std::upper_bound(ovl_funcs.begin(), ovl_funcs.end(), l.entry);
              cps.noSplit.emplace_back(std::min(l.bodyStart, l.entry),
                                       nx != ovl_funcs.end() ? *nx : rangeEnd(l.entry));
            }
          const auto cp = findCodePointerEntries(cps, ovl_funcs);
          for (uint32_t a : cp.entries)
            fmt::print("  [{}] code pointer entry 0x{:08X}\n", ovl_name, a);
          for (uint32_t a : cp.tails)
            fmt::print("  [{}] code pointer shared block 0x{:08X}\n", ovl_name, a);
          // Switch tables are the bulk of the code pointers in data: count them.
          size_t caseLabels = 0;
          for (const auto &[a, why] : cp.rejected)
            if (why == kCodePointerSwitchCase)
              ++caseLabels;
            else
              fmt::print("  [{}] code pointer 0x{:08X} rejected: {}\n", ovl_name, a, why);
          fmt::print("  [{}] code pointers: {} data words, {} new entries (+{} shared "
                     "blocks), {} rejected ({} switch case labels)\n",
                     ovl_name, cp.pointerWords, cp.entries.size(), cp.tails.size(),
                     cp.rejected.size(), caseLabels);
          ovl_funcs.insert(ovl_funcs.end(), cp.entries.begin(), cp.entries.end());
          ovl_funcs.insert(ovl_funcs.end(), cp.tails.begin(), cp.tails.end());
          std::sort(ovl_funcs.begin(), ovl_funcs.end());
          ovl_funcs.erase(std::unique(ovl_funcs.begin(), ovl_funcs.end()), ovl_funcs.end());
        }

        // This overlay's own names. They stay out of addr_to_name: several
        // overlays share addresses, and the main dispatch table must not
        // bind an address to whichever overlay was emitted last.
        std::map<uint32_t, std::string> ovlNames;
        for (uint32_t fAddr : ovl_funcs) {
          std::string fName = fmt::format("overlay_{}__{:08X}", ovl_name, fAddr);
          ovlNames[fAddr] = fName;
          result_cpp += fmt::format(
              "void {}(uint8_t* rdram, recomp_context* ctx);\n", fName);
        }

        // Emit overlay functions
        if (!ovl_data.empty() &&
            ovl_codeOffset + ovl_codeSize <= ovl_data.size()) {
          const uint8_t *code = ovl_data.data() + ovl_codeOffset;
          curOverlayNames = &ovlNames;
          OverlayImage &ovlImage = ovlImages[ovl_name];
          ovlImage.base = ovl_ramBase;
          ovlImage.bytes.assign(code, code + ovl_codeSize);
          ovlImage.smc.insert(smcImm.begin(), smcImm.end());
          size_t ovlJumpTables = 0;
          const WordReader ovlReader = [&](uint32_t a, uint32_t &word) {
            if (a < ovl_ramBase || a + 4 > ovl_ramBase + ovl_codeSize)
              return false;
            const uint8_t *ptr = code + (a - ovl_ramBase);
            word = ptr[0] | (ptr[1] << 8) | (ptr[2] << 16) | (ptr[3] << 24);
            return true;
          };

          for (size_t fi = 0; fi < ovl_funcs.size(); ++fi) {
            uint32_t fAddr = ovl_funcs[fi];
            uint32_t fEnd = (fi + 1 < ovl_funcs.size())
                                ? ovl_funcs[fi + 1]
                                : (ovl_ramBase + ovl_codeSize);
            fEnd = std::min(fEnd, rangeEnd(fAddr));
            uint32_t localOff = fAddr - ovl_ramBase;
            auto wordAt = [&](uint32_t a) {
              const uint8_t *ptr = code + (a - ovl_ramBase);
              return static_cast<uint32_t>(ptr[0] | (ptr[1] << 8) |
                                           (ptr[2] << 16) | (ptr[3] << 24));
            };
            // Where control goes if it runs off the end: the next function,
            // unless the code ends in an unconditional jump. A function that
            // ends on a jump or branch keeps its delay slot, even when that
            // word is also the next function's first instruction (hand-written
            // asm enters through delay slots).
            uint32_t fallThrough = 0;
            if (fEnd > fAddr && fEnd + 4 <= ovl_ramBase + ovl_codeSize) {
              const Instruction last = MipsDecoder::decode(wordAt(fEnd - 4));
              if (last.hasBranchDelaySlot())
                fEnd += 4;
            }
            {
              // The control instruction is the one before the final delay
              // slot; a one-word body has none and always falls through.
              bool uncond = false;
              if (fEnd >= fAddr + 8) {
                const Instruction ctl = MipsDecoder::decode(wordAt(fEnd - 8));
                uncond = ctl.id == InstrId::J || ctl.id == InstrId::JR ||
                         (ctl.id == InstrId::BEQ && ctl.rs == 0 && ctl.rt == 0);
              }
              if (!uncond && fEnd > fAddr && fEnd < ovl_ramBase + ovl_codeSize)
                fallThrough = fEnd;
            }
            uint32_t fSize = fEnd - fAddr;
            if (fSize < 4 || localOff + fSize > ovl_codeSize)
              continue;

            // The translated body is [bStart, fEnd). It starts below fAddr
            // only for a [[local_jumps]] function.
            LocalJumps *lj = nullptr;
            for (auto &l : localJumps)
              if (l.module == ovl_name && l.entry == fAddr)
                lj = &l;
            if (lj && (lj->bodyStart < ovl_ramBase ||
                       rangeEnd(lj->bodyStart) != rangeEnd(fAddr))) {
              fmt::print(stderr,
                         "FATAL: local_jumps {} 0x{:08X}: body_start 0x{:08X} is not in "
                         "the entry's code range\n",
                         ovl_name, fAddr, lj->bodyStart);
              std::exit(1);
            }
            const uint32_t bStart = lj ? lj->bodyStart : fAddr;
            const uint32_t bSize = fEnd - bStart;
            const uint32_t bOff = bStart - ovl_ramBase;

            uint32_t numInstrs = bSize / 4;
            RecompFunction rfunc;
            rfunc.name = ovlNames[fAddr];
            rfunc.address = bStart;
            rfunc.size = bSize;
            rfunc.fallThrough = fallThrough;
            rfunc.instructions.resize(numInstrs);
            rfunc.isLabelTarget.resize(numInstrs, false);
            if (lj) {
              lj->used = true;
              rfunc.entry = fAddr;
              for (uint32_t t : lj->labels) {
                if (t < bStart || t >= fEnd || (t & 3)) {
                  fmt::print(stderr,
                             "FATAL: local_jumps {} 0x{:08X}: label 0x{:08X} outside "
                             "[0x{:08X}, 0x{:08X})\n",
                             ovl_name, fAddr, t, bStart, fEnd);
                  std::exit(1);
                }
                rfunc.extraLabels.push_back(t);
              }
            }

            for (uint32_t ii = 0; ii < numInstrs; ++ii) {
              const uint8_t *ptr = code + bOff + (ii * 4);
              rfunc.instructions[ii] =
                  ptr[0] | (ptr[1] << 8) | (ptr[2] << 16) | (ptr[3] << 24);
              applyPatches(ovl_name, bStart + ii * 4, rfunc.instructions[ii], rfunc);

              Instruction inst = MipsDecoder::decode(rfunc.instructions[ii]);
              if (inst.category == InstrCategory::Branch) {
                uint32_t pc = bStart + (ii * 4);
                uint32_t target = inst.branchTarget(pc);
                if (target >= bStart && target < bStart + bSize) {
                  uint32_t idx = (target - bStart) / 4;
                  if (idx < numInstrs)
                    rfunc.isLabelTarget[idx] = true;
                }
              } else if (inst.category == InstrCategory::Jump &&
                         (inst.id == InstrId::J || inst.id == InstrId::JAL)) {
                uint32_t pc = bStart + (ii * 4);
                uint32_t target = inst.jumpTarget(pc);
                if (target >= bStart && target < bStart + bSize) {
                  uint32_t idx = (target - bStart) / 4;
                  if (idx < numInstrs)
                    rfunc.isLabelTarget[idx] = true;
                }
              }
            }
            // Switch jump tables, read from this overlay's own image. A
            // [[local_jumps]] function's targets are configured instead.
            for (uint32_t ii = 0; !lj && ii < numInstrs; ++ii) {
              Instruction inst = MipsDecoder::decode(rfunc.instructions[ii]);
              if (inst.id != InstrId::JR || inst.rs == 31)
                continue;
              auto targets = detectJumpTable(rfunc.instructions, ii, ovlReader, bStart);
              if (targets.empty())
                targets = ps1recomp::detectComputedCodeJump(rfunc.instructions, ii, bStart);
              if (targets.empty())
                continue;
              JumpTableEntry jt;
              jt.jrInstrIdx = ii;
              jt.targets = std::move(targets);
              rfunc.jumpTables.push_back(std::move(jt));
              ++ovlJumpTables;
            }

            for (uint32_t a : smcImm)
              if (a >= bStart && a < bStart + bSize) {
                rfunc.smcImmediates.push_back(a);
                smcPlaced.insert(a);
              }
            if (auto hk = overlayEntryHooks.find({ovl_name, fAddr});
                hk != overlayEntryHooks.end()) {
              rfunc.entryHook = hk->second;
              overlayHooked.insert(hk->first);
            }
            result_cpp += emitter.emitFunction(rfunc);
            result_cpp += "\n";
            ovlImage.bodies.emplace_back(bStart, fEnd);

            // Identify the function by its own bytes: the first two words
            // for a cheap per-call check, and a hash of up to 256 bytes.
            OverlayCandidate cand;
            cand.addr = fAddr;
            cand.name = rfunc.name;
            cand.overlay = ovl_name;
            // At least 8 bytes, so the two checked words are always covered;
            // the bytes come from the image, not just this function.
            cand.len = std::min<uint32_t>(std::max<uint32_t>(fSize, 8),
                                          ovl_ramBase + ovl_codeSize - fAddr);
            cand.len = std::min<uint32_t>(cand.len, 256);
            // The game rewrites smc_immediates in RAM: hash only up to the
            // first one, so the resident check still matches afterwards.
            // In the first two words the immediate is masked instead.
            for (uint32_t a : smcImm) {
              if (a == fAddr)
                cand.m0 = 0xFFFF0000u;
              else if (a == fAddr + 4)
                cand.m1 = 0xFFFF0000u;
              else if (a > fAddr + 4 && a < fAddr + cand.len)
                cand.len = a - fAddr;
            }
            cand.hash = 1469598103934665603ull; // FNV-1a 64
            for (uint32_t b = 0; b < cand.len; ++b) {
              uint8_t v = code[localOff + b];
              if (b < 8)
                v &= static_cast<uint8_t>(((b < 4) ? cand.m0 : cand.m1) >> (8 * (b & 3)));
              cand.hash ^= v;
              cand.hash *= 1099511628211ull;
            }
            cand.w0 = wordAt(fAddr) & cand.m0;
            cand.w1 = cand.len >= 8 ? (wordAt(fAddr + 4) & cand.m1) : 0;
            cand.wl = wordAt(fAddr + ((cand.len - 4) & ~3u));
            ovlCandidates.push_back(std::move(cand));
          }
          curOverlayNames = nullptr;
          fmt::print("  [{}] {} jump tables\n", ovl_name, ovlJumpTables);
          for (uint32_t a : smcImm)
            if (!smcPlaced.count(a)) {
              fmt::print(stderr, "FATAL: {} smc immediate 0x{:08X} is in no function\n",
                         ovl_name, a);
              std::exit(1);
            }
          if (!smcImm.empty())
            fmt::print("  [{}] {} self-modified immediates read from RAM\n", ovl_name,
                       smcImm.size());
        } else if (ovl_data.empty()) {
          // No binary data -- emit stubs for declared functions
          for (auto fAddr : ovl_funcs) {
            result_cpp +=
                fmt::format("void {}(uint8_t* rdram, recomp_context* ctx) "
                            "{{ /* Overlay stub -- no binary data */ }}\n",
                            ovlNames[fAddr]);
          }
        }

        // Register overlay section for tracking
        OverlaySection sec;
        sec.name = ovl_name;
        sec.ramBase = ovl_ramBase;
        sec.size = ovl_codeSize;
        sec.functions = ovl_funcs;
        overlayHandler.addOverlay(std::move(sec));

        fmt::print("  Overlay [{}]: ram=0x{:08X}, size={}, {} functions\n",
                   ovl_name, ovl_ramBase, ovl_codeSize, ovl_funcs.size());
      }
    }

    for (const auto &[key, hook] : overlayEntryHooks)
      if (!overlayHooked.count(key))
        fmt::print(stderr,
                   "WARNING: entry hook '{}' at {} 0x{:08X} not emitted (not a translated "
                   "function of that overlay)\n",
                   hook, key.first, key.second);

    // Overlay candidates: for each address, the overlay functions that can
    // live there. recomp_overlay_lookup picks the one whose bytes are in RAM,
    // and caches the choice until a CD DMA (ps1_code_epoch) or a change in
    // the first two words says the slot may have been reloaded.
    {
      std::sort(ovlCandidates.begin(), ovlCandidates.end(),
                [](const OverlayCandidate &a, const OverlayCandidate &b) {
                  return a.addr < b.addr;
                });
      // Candidates whose own check can't tell them apart (same masked first
      // words and hash) each get a discriminator word against every such
      // rival: the first word of its overlay's code that differs.
      size_t ties = 0, split = 0;
      for (size_t lo = 0; lo < ovlCandidates.size();) {
        size_t hi = lo;
        while (hi < ovlCandidates.size() && ovlCandidates[hi].addr == ovlCandidates[lo].addr)
          ++hi;
        for (size_t i = lo; i < hi; ++i)
          for (size_t j = lo; j < hi; ++j) {
            auto &a = ovlCandidates[i];
            const auto &b = ovlCandidates[j];
            if (i == j || a.len != b.len || a.hash != b.hash || a.w0 != b.w0 ||
                a.w1 != b.w1 || a.m0 != b.m0 || a.m1 != b.m1 || a.overlay == b.overlay)
              continue;
            const auto &ia = ovlImages.at(a.overlay), &ib = ovlImages.at(b.overlay);
            const auto d = findDiscriminatorWord(ia, ib);
            if (!d) {
              if (i < j && ties++ < 10)
                fmt::print("  Warning: overlays {} and {} have the same code "
                           "wherever both have it (0x{:08X}); the larger is tried first\n",
                           a.overlay, b.overlay, a.addr);
              continue;
            }
            uint32_t w = 0;
            ia.word(*d, w);
            if (std::none_of(a.checks.begin(), a.checks.end(),
                             [&](const auto &c) { return c.first == *d; }))
              a.checks.emplace_back(*d, w);
            if (i < j)
              ++split;
          }
        lo = hi;
      }
      // Lookup takes the first candidate that matches. Try those with
      // discriminators first, then, among ties, the larger overlay: where a
      // smaller one's code is a prefix of a larger one's (PLG005 of PLG053,
      // PLG246 of PLG081), the larger translation also runs the smaller
      // correctly: the instructions it can reach are the same, and any code
      // of its own past the smaller image's end is unreachable from them. Not
      // the other way round: the smaller's last function may stop at its
      // image's end where the larger's code goes on.
      std::stable_sort(ovlCandidates.begin(), ovlCandidates.end(),
                       [&](const OverlayCandidate &a, const OverlayCandidate &b) {
                         if (a.addr != b.addr)
                           return a.addr < b.addr;
                         if (a.checks.size() != b.checks.size())
                           return a.checks.size() > b.checks.size();
                         return ovlImages.at(a.overlay).bytes.size() >
                                ovlImages.at(b.overlay).bytes.size();
                       });
      if (split)
        fmt::print("  {} overlay candidate pair(s) with the same bytes told apart by a "
                   "discriminator word\n", split);
      if (ties)
        fmt::print("  {} overlay candidate pair(s) with identical code\n", ties);

      result_cpp += "\n// Overlay candidates\n";
      result_cpp += "#include <algorithm>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n"
                    "#include <unordered_map>\n\n";
      result_cpp += "typedef void (*recomp_ovl_func_t)(uint8_t*, recomp_context*);\n";
      result_cpp += "extern \"C\" uint32_t ps1_code_epoch();\n";
      result_cpp += "struct RecompOvlCand { uint32_t addr; recomp_ovl_func_t fn; "
                    "uint32_t len; uint64_t hash; uint32_t w0, w1, wl; const char* overlay; "
                    "uint32_t m0, m1; uint32_t chk, nchk; };\n";
      // Discriminator words: {address, value} pairs, indexed by chk/nchk.
      result_cpp += "static const uint32_t recomp_ovl_checks[] = {\n";
      size_t nChecks = 0;
      for (const auto &c : ovlCandidates)
        for (const auto &[ca, cw] : c.checks) {
          result_cpp += fmt::format("    0x{:08X}u, 0x{:08X}u,\n", ca, cw);
          ++nChecks;
        }
      if (!nChecks)
        result_cpp += "    0u, 0u,\n";
      result_cpp += "};\n";
      result_cpp += "static const RecompOvlCand recomp_ovl_cands[] = {\n";
      size_t chk = 0;
      for (const auto &c : ovlCandidates) {
        result_cpp += fmt::format(
            "    {{ 0x{:08X}u, {}, {}u, 0x{:016X}ull, 0x{:08X}u, 0x{:08X}u, 0x{:08X}u, \"{}\", "
            "0x{:08X}u, 0x{:08X}u, {}u, {}u }},\n",
            c.addr, c.name, c.len, c.hash, c.w0, c.w1, c.wl, c.overlay, c.m0, c.m1, chk,
            c.checks.size());
        chk += c.checks.size();
      }
      if (ovlCandidates.empty())
        result_cpp += "    { 0u, nullptr, 0u, 0ull, 0u, 0u, 0u, \"\", 0u, 0u, 0u, 0u },\n";
      result_cpp += "};\n";
      result_cpp += fmt::format("static const size_t recomp_ovl_cand_count = {};\n",
                                ovlCandidates.size());
      result_cpp += fmt::format("static const bool recomp_ovl_verify = {};\n\n",
                                ovlVerify ? "true" : "false");
      result_cpp += R"CPP(static std::pair<const RecompOvlCand*, const RecompOvlCand*>
recomp_ovl_range(uint32_t addr) {
    const RecompOvlCand* b = recomp_ovl_cands;
    const RecompOvlCand* e = recomp_ovl_cands + recomp_ovl_cand_count;
    auto lo = std::lower_bound(b, e, addr,
        [](const RecompOvlCand& c, uint32_t a) { return c.addr < a; });
    auto hi = lo;
    while (hi != e && hi->addr == addr) ++hi;
    return {lo, hi};
}

int recomp_overlay_candidate_count(uint32_t addr) {
    auto r = recomp_ovl_range(addr);
    return static_cast<int>(r.second - r.first);
}

recomp_ovl_func_t recomp_overlay_lookup(uint8_t* rdram, uint32_t addr) {
    auto [lo, hi] = recomp_ovl_range(addr);
    if (lo == hi) return nullptr;
    // [overlay_dispatch] verify_resident = false: bind to the first candidate
    // without checking RAM (for loaders that relocate or patch overlays).
    if (!recomp_ovl_verify) return lo->fn;
    const uint32_t phys = addr & 0x1FFFFFu;
    if (phys + 8u > 0x200000u) return nullptr;
    const uint8_t* p = rdram + phys;
    auto word = [p](uint32_t off) { uint32_t w; std::memcpy(&w, p + off, 4); return w; };
    const uint32_t w0 = word(0), w1 = word(4);
    // Discriminator words: the overlay around this function is the right one.
    auto checks_ok = [rdram](const RecompOvlCand* k) {
        for (uint32_t i = 0; i < k->nchk; ++i) {
            const uint32_t a = recomp_ovl_checks[2 * (k->chk + i)] & 0x1FFFFFu;
            uint32_t w;
            if (a + 4u > 0x200000u) return false;
            std::memcpy(&w, rdram + a, 4);
            if (w != recomp_ovl_checks[2 * (k->chk + i) + 1]) return false;
        }
        return true;
    };
    struct Cached { uint32_t epoch; uint32_t w0, w1, wl, loff; const RecompOvlCand* cand; };
    static thread_local std::unordered_map<uint32_t, Cached> cache;
    const uint32_t epoch = ps1_code_epoch();
    auto& c = cache[addr];
    // A hit needs the same CD-load epoch, the same first two words, the
    // same last hashed word and its discriminator words, so a CPU-copied
    // overlay that shares the prologue is still caught most of the time.
    if (c.cand && c.epoch == epoch && c.w0 == w0 && c.w1 == w1 && word(c.loff) == c.wl &&
        checks_ok(c.cand))
        return c.cand->fn;
    const RecompOvlCand* hashOnly = nullptr;
    for (auto it = lo; it != hi; ++it) {
        if ((w0 & it->m0) != it->w0 || (w1 & it->m1) != it->w1) continue;
        if (phys + it->len > 0x200000u) continue;
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i < it->len; ++i) {
            uint8_t v = p[i];
            if (i < 8) v &= static_cast<uint8_t>(((i < 4) ? it->m0 : it->m1) >> (8 * (i & 3)));
            h ^= v; h *= 1099511628211ull;
        }
        if (h != it->hash) continue;
        if (!checks_ok(&*it)) {
            if (!hashOnly) hashOnly = &*it;
            continue;
        }
        c = Cached{epoch, w0, w1, it->wl, (it->len - 4) & ~3u, &*it};
        // PS1_OVL_TRACE=1: name each overlay the first time code of it runs.
        static const bool trace = [] {
            const char* e = std::getenv("PS1_OVL_TRACE");
            return e && *e && std::strcmp(e, "0") != 0;
        }();
        if (trace) {
            static thread_local std::unordered_map<const char*, bool> seen;
            if (!seen[it->overlay]) {
                seen[it->overlay] = true;
                std::printf("[OVL] %s first runs at 0x%08X\n", it->overlay, addr);
                std::fflush(stdout);
            }
        }
        return it->fn;
    }
    c.cand = nullptr;
    // The function's own bytes matched but no discriminator did: something
    // rewrote a discriminator word. Run that candidate rather than nothing
    // (as before discriminators existed), uncached, and say so once.
    if (hashOnly) {
        static thread_local std::unordered_map<uint32_t, bool> warned;
        if (!warned[addr]) {
            warned[addr] = true;
            std::printf("[OVL] 0x%08X: no discriminator matched; running %s's copy\n",
                        addr, hashOnly->overlay);
            std::fflush(stdout);
        }
        return hashOnly->fn;
    }
    return nullptr;
}

)CPP";
    }

    // Emit overlay table
    // Runtime uses this to know which overlays exist and their address ranges
    if (overlayHandler.overlayCount() > 0) {
      result_cpp += "\n// Overlay Table\n";
      result_cpp += "#include <vector>\n";
      result_cpp += "#include <string>\n\n";
      result_cpp += "struct OverlayInfo {\n";
      result_cpp += "    std::string name;\n";
      result_cpp += "    uint32_t ramBase;\n";
      result_cpp += "    uint32_t size;\n";
      result_cpp += "    int index;\n";
      result_cpp += "};\n\n";
      result_cpp += "static std::vector<OverlayInfo> recomp_overlay_table = {\n";
      int idx = 0;
      for (const auto &ovl : overlayHandler.overlays()) {
        result_cpp += fmt::format(
            "    {{ \"{}\", 0x{:08X}, {}, {} }},\n", ovl.name, ovl.ramBase,
            ovl.size, idx++);
      }
      result_cpp += "};\n\n";
    }

    // Emit dispatch table
    // This allows CALL_INDIRECT / JUMP_INDIRECT to resolve
    // addresses to recompiled functions at runtime.
    // Uses std::unordered_map for O(1) average-case lookup.
    result_cpp += "\n// Dispatch Table\n";
    result_cpp += "// Maps PS1 addresses to recompiled function pointers\n";
    result_cpp += "// Populated once at startup, queried on every indirect call/jump\n\n";
    result_cpp += "#include <unordered_map>\n";
    result_cpp += "#include <cstdlib>\n"; // getenv, abort
    result_cpp += "#include <cstring>\n"; // strcmp
    result_cpp += "#include <cstdio>\n\n"; // fflush
    result_cpp +=
        "typedef void (*recomp_func_t)(uint8_t*, recomp_context*);\n\n";

    // Global dispatch table (unordered_map)
    result_cpp += "static std::unordered_map<uint32_t, recomp_func_t> recomp_func_table;\n";
    result_cpp += "static bool recomp_table_ready = false;\n\n";

    // Init function: populate the map once
    result_cpp += "void recomp_init_dispatch_table() {\n";
    result_cpp += fmt::format("    recomp_func_table.reserve({});\n",
                              addr_to_name.size() + 16);
    for (const auto &[addr, name] : addr_to_name) {
      result_cpp += fmt::format("    recomp_func_table[0x{:08X}] = {};\n", addr, name);
    }
    result_cpp += "    recomp_table_ready = true;\n";
    result_cpp += "}\n\n";

    // Lookup function
    result_cpp += "recomp_func_t recomp_lookup(uint32_t addr) {\n";
    result_cpp += "    auto it = recomp_func_table.find(addr);\n";
    result_cpp += "    return (it != recomp_func_table.end()) ? it->second : nullptr;\n";
    result_cpp += "}\n\n";

    // Main dispatch function -- body lives in dispatch_emitter.cpp so the
    // unmapped-target policy it encodes can be pinned by tests.
    result_cpp += ps1recomp::emitDispatchBody();

    for (const auto &cp : codePatches) {
      if (cp.applied == 0) {
        fmt::print(stderr, "FATAL: patch {} 0x{:08X} ({}) is in no translated function\n",
                   cp.module, cp.address, cp.note);
        return 1;
      }
      fmt::print("Patched {} 0x{:08X}: 0x{:08X} -> 0x{:08X} ({}){}\n", cp.module, cp.address,
                 cp.expected, cp.replacement, cp.note,
                 cp.applied > 1 ? fmt::format(" in {} functions", cp.applied) : "");
    }
    for (const auto &lj : localJumps) {
      if (!lj.used) {
        fmt::print(stderr, "FATAL: local_jumps {} 0x{:08X} matches no overlay function\n",
                   lj.module, lj.entry);
        return 1;
      }
      fmt::print("Local jumps {} 0x{:08X}: body from 0x{:08X}, {} labels\n", lj.module,
                 lj.entry, lj.bodyStart, lj.labels.size());
    }

    std::ofstream out(output_path);
    if (!out) {
      fmt::print(stderr, "Failed to write output to {}\n", output_path);
      return 1;
    }
    out << result_cpp;
    fmt::print("Success! Emitted Recompiled source to: {}\n", output_path);
    fmt::print("  Dispatch table: {} entries\n", addr_to_name.size());

  } catch (const std::exception &e) {
    fmt::print(stderr, "Error parsing config: {}\n", e.what());
    return 1;
  }

  return 0;
}
