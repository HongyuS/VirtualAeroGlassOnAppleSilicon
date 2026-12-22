// Real Apple Silicon HVF regression test for direct EL1 delivery of architectural UD2 (0F 0B)
// in hybrid mode, while preserving ENGINE_RUN_FALLBACK (FB_UD) for non-UD2 BADUD / >15B / LOCK forms.
import CEngine
import Engine
import Foundation

final class HvfUd2El1DeliveryTest {
    nonisolated(unsafe) static var current: HvfUd2El1DeliveryTest?
    let ramBytes: UInt64 = 16 << 20
    var ram: UnsafeMutableRawPointer!
    var engineHandle: OpaquePointer?
    var exitCode: UInt32 = 255

    let pml4GPA: UInt64      = 0x1000
    let pdptGPA: UInt64      = 0x2000
    let pdGPA: UInt64        = 0x3000
    let gdtGPA: UInt64       = 0x4000
    let idtGPA: UInt64       = 0x5000
    let dataGPA: UInt64      = 0x6000
    let code64GPA: UInt64    = 0x7000
    let compat32GPA: UInt64  = 0x8000
    let udHandlerGPA: UInt64 = 0x9000
    let resume64GPA: UInt64  = 0xA000
    let probesGPA: UInt64    = 0xB000
    let stackTop: UInt64     = 0xD000

    var expectedRips: [String: UInt64] = [:]
    var probeRips: [(String, UInt64)] = []

    func ptr(_ gpa: UInt64) -> UnsafeMutableRawPointer { ram + Int(gpa) }
    func loadU64(_ gpa: UInt64) -> UInt64 { ptr(gpa).load(as: UInt64.self) }
    func storeU64(_ gpa: UInt64, _ v: UInt64) { ptr(gpa).storeBytes(of: v, as: UInt64.self) }

    func u16LE(_ v: UInt16) -> [UInt8] { [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF)] }
    func u32LE(_ v: UInt32) -> [UInt8] {
        [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF), UInt8((v >> 16) & 0xFF), UInt8((v >> 24) & 0xFF)]
    }
    func u64LE(_ v: UInt64) -> [UInt8] { (0..<8).map { UInt8((v >> ($0 * 8)) & 0xFF) } }

    func writeBytes(_ gpa: UInt64, _ bytes: [UInt8]) {
        bytes.withUnsafeBytes { buf in _ = memcpy(ptr(gpa), buf.baseAddress!, buf.count) }
    }

    func installIdtGate(vector: Int, handler: UInt64) {
        let off = idtGPA + UInt64(vector * 16)
        let lo = (handler & 0xFFFF)
               | (UInt64(0x08) << 16)
               | (UInt64(0x8E) << 40) // present 64-bit interrupt gate, DPL=0
               | (((handler >> 16) & 0xFFFF) << 48)
        let hi = handler >> 32
        storeU64(off, lo)
        storeU64(off + 8, hi)
    }

    func setupMemory() {
        var mem: UnsafeMutableRawPointer?
        precondition(posix_memalign(&mem, 16384, Int(ramBytes)) == 0 && mem != nil)
        ram = mem!
        memset(ram, 0, Int(ramBytes))

        // Identity-map 0..16 MiB via 2 MiB pages
        storeU64(pml4GPA, pdptGPA | 0x3)
        storeU64(pdptGPA, pdGPA | 0x3)
        for i in 0..<8 {
            storeU64(pdGPA + UInt64(i * 8), UInt64(i << 21) | 0x83)
        }

        // GDT: 0x00 null, 0x08 64-bit code, 0x10 data, 0x18 32-bit compat code (D=1, L=0)
        storeU64(gdtGPA + 0x00, 0)
        storeU64(gdtGPA + 0x08, 0x00AF_9A00_0000_FFFF)
        storeU64(gdtGPA + 0x10, 0x00CF_9200_0000_FFFF)
        storeU64(gdtGPA + 0x18, 0x00CF_9A00_0000_FFFF)

        // Data slots:
        //   +0xE0: last_ud_cs
        //   +0xE8: resume_rip
        //   +0xF0: ud_count
        //   +0xF8: last_ud_rip
        installIdtGate(vector: 6, handler: udHandlerGPA)
        var udh: [UInt8] = []
        udh += [0x50]                                                   // push rax
        udh += [0x48, 0xFF, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF0)) // inc qword [ud_count]
        udh += [0x48, 0x8B, 0x44, 0x24, 0x08]                           // mov rax, [rsp+8] (RIP)
        udh += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF8)) // mov [last_ud_rip], rax
        udh += [0x48, 0x8B, 0x44, 0x24, 0x10]                           // mov rax, [rsp+16] (CS)
        udh += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xE0)) // mov [last_ud_cs], rax
        udh += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xE8)) // mov rax, [resume_rip]
        udh += [0x48, 0x89, 0x44, 0x24, 0x08]                           // mov [rsp+8], rax
        udh += [0x58]                                                   // pop rax
        udh += [0x48, 0xCF]                                             // iretq
        writeBytes(udHandlerGPA, udh)

        // Helper to emit a 64-bit UD2 probe + record (ud_count, last_ud_rip, last_ud_cs) into data slots
        var c: [UInt8] = []
        func emitUd2Case(_ name: String, bytes: [UInt8], outBase: UInt64) {
            let resumePlaceholder = c.count + 2
            c += [0x48, 0xB8] + u64LE(0)                                   // mov rax, resume_rip
            c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xE8))  // mov [resume_rip], rax
            let udRip = code64GPA + UInt64(c.count)
            expectedRips[name] = udRip
            c += bytes
            let resumeRip = code64GPA + UInt64(c.count)
            for k in 0..<8 { c[resumePlaceholder + k] = UInt8((resumeRip >> (k * 8)) & 0xFF) }
            c += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF0))  // mov rax, [ud_count]
            c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + outBase))
            c += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF8))  // mov rax, [last_ud_rip]
            c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + outBase + 8))
            c += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xE0))  // mov rax, [last_ud_cs]
            c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + outBase + 16))
        }

        // T1: bare 64-bit UD2 (0F 0B)
        emitUd2Case("T1_bare", bytes: [0x0F, 0x0B], outBase: 0x00)

        // T2: tight 200x UD2 loop (models Vista spsys.sys kernel #UD trap storm)
        c += [0x48, 0xC7, 0xC1] + u32LE(200) // mov rcx, 200
        let loopTop = c.count
        let loopResumePh = c.count + 2
        c += [0x48, 0xB8] + u64LE(0)
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xE8))
        let loopUdRip = code64GPA + UInt64(c.count)
        expectedRips["T2_loop"] = loopUdRip
        c += [0x0F, 0x0B]
        let loopResumeRip = code64GPA + UInt64(c.count)
        for k in 0..<8 { c[loopResumePh + k] = UInt8((loopResumeRip >> (k * 8)) & 0xFF) }
        c += [0x48, 0xFF, 0xC9] // dec rcx
        let jnzNext = c.count + 2
        let rel8 = Int8(loopTop - jnzNext)
        c += [0x75, UInt8(bitPattern: rel8)] // jnz loopTop
        c += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF0))
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x18))
        c += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF8))
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x20))

        // T3: prefixed architectural UD2 (<= 15 bytes)
        emitUd2Case("T3a_66", bytes: [0x66, 0x0F, 0x0B], outBase: 0x30)
        emitUd2Case("T3b_48", bytes: [0x48, 0x0F, 0x0B], outBase: 0x48)
        emitUd2Case("T3c_F3", bytes: [0xF3, 0x0F, 0x0B], outBase: 0x60)

        // Exit Phase 1a (64-bit UD2 suite) cleanly via port 0xF4
        c += [0xB0, 0x00, 0xE6, 0xF4] // mov al, 0; out 0xF4, al
        writeBytes(code64GPA, c)

        // Phase 1b (32-bit compat mode CS=0x18): set [resume_rip] = compatResume,
        // execute 0F 0B in compat32 -> 64-bit #UD IDT handler -> iretq back to compat32 -> exit via port 0xF4.
        var c32: [UInt8] = []
        let c32ResPh = c32.count + 1
        c32 += [0xB8] + u32LE(0)                                // mov eax, compatResume
        c32 += [0x89, 0x05] + u32LE(UInt32(dataGPA + 0xE8))     // mov [resume_rip], eax
        c32 += [0x31, 0xC0]                                     // xor eax, eax
        c32 += [0x89, 0x05] + u32LE(UInt32(dataGPA + 0xEC))     // mov [resume_rip+4], eax
        let c32UdRip = compat32GPA + UInt64(c32.count)
        expectedRips["T4_compat32"] = c32UdRip
        c32 += [0x0F, 0x0B]                                     // ud2 in 32-bit compat mode
        let c32ResumeRip = compat32GPA + UInt64(c32.count)
        for k in 0..<4 { c32[c32ResPh + k] = UInt8((c32ResumeRip >> (k * 8)) & 0xFF) }
        c32 += [0xB0, 0x00, 0xE6, 0xF4]                         // mov al, 0; out 0xF4, al
        writeBytes(compat32GPA, c32)

        // Phase 2 fallback-oracle probes (each placed at its own 64-byte slot under probesGPA)
        let probes: [(String, [UInt8])] = [
            ("T5a_rex_before_vex", [0x40, 0xC5, 0xF8, 0x77]),                     // REX before VEX -> SVC_UD
            ("T5b_prefetch_reg",   [0x0F, 0x0D, 0xC0]),                           // 0F 0D /reg -> SVC_UD
            ("T6a_overlong_16b",   Array(repeating: 0x66, count: 14) + [0x0F, 0x0B]), // 16-byte >15B -> #GP via TCG
            ("T6b_lock_ud2",       [0xF0, 0x0F, 0x0B]),                           // LOCK UD2 -> SVC_UD
        ]
        for (idx, (name, bytes)) in probes.enumerated() {
            let addr = probesGPA + UInt64(idx * 64)
            writeBytes(addr, bytes)
            probeRips.append((name, addr))
        }
    }

    func baseState(rip: UInt64) -> EngineX86State {
        var st = EngineX86State()
        st.rip = rip
        st.gpr.4 = stackTop
        st.cr0 = 0x8001_0033
        st.cr3 = pml4GPA
        st.cr4 = 0x40620
        st.xcr0 = 7
        st.efer = 0xD01
        st.rflags = 2
        st.gdt_base = gdtGPA
        st.gdt_limit = 0x1F
        st.idt_base = idtGPA
        st.idt_limit = 0xFF
        st.sel.1 = 0x08
        st.sel.2 = 0x10
        st.mxcsr = 0x1F80
        st.fcw = 0x37F
        return st
    }

    func run() -> Int32 {
        HvfUd2El1DeliveryTest.current = self
        setupMemory()
        var cfg = EngineConfig(
            ram_bytes: ramBytes,
            ram_host: ram,
            kernel_model: true,
            precise_flags: true,
            tso: true,
            tzcnt_lzcnt: true,
            ram_below_4g: 0,
            hybrid: true, // CRITICAL: hybrid mode enabled!
            x87_mode: UInt32(ENGINE_X87_MODE_BALANCED))
        var ops = EngineMachineOps(
            opaque: nil,
            mmio_read: { _, _, _ in 0 },
            mmio_write: { _, _, _, _ in },
            port_read: { _, _, _ in 0 },
            port_write: { _, port, size, val in
                guard let t = HvfUd2El1DeliveryTest.current else { return }
                if port == 0xF4 {
                    t.exitCode = size == 1 ? (val & 0xFF) : val
                    if let h = t.engineHandle { engine_request_boundary(h) }
                }
            },
            read_msr: { _, _, _ in false },
            write_msr: { _, _, _ in false },
            cpuid: { _, _, _, out in
                guard let out else { return }
                out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 0
            },
            acknowledge_interrupt: { _ in -1 },
            has_interrupt_waiting: { _ in false },
            wait_for_interrupt: { _, _ in false },
            apic_eoi: { _, _ in },
            apic_icr: { _, _ in },
            poll_and_ack_interrupt: nil,
            cpuid_ex: nil,
            qos_sample: nil)

        guard let h = engine_create(&cfg, &ops) else {
            fputs("FAIL: engine_create returned nil\n", stderr)
            return 1
        }
        engineHandle = h
        defer {
            engineHandle = nil
            engine_destroy(h)
            free(ram)
        }

        func runCase(_ stIn: EngineX86State) -> (EngineRunResult, EngineX86State, String) {
            exitCode = 255
            var st = stIn
            engine_set_state(h, &st)
            let res = CEngine.engine_run(h)
            var after = EngineX86State()
            engine_get_state(h, &after)
            let errTxt = engine_error_text(h).map { String(cString: $0) } ?? "<none>"
            return (res, after, errTxt)
        }

        // Phase 1a: ALL 64-bit architectural UD2 cases must run straight through in hybrid mode with ZERO fallbacks!
        let (res, after, errTxt) = runCase(baseState(rip: code64GPA))
        guard res == ENGINE_RUN_BOUNDARY && exitCode == 0 else {
            fputs(String(format: "FAIL Phase 1a: expected ENGINE_RUN_BOUNDARY(1), got res=%u exit=%u err=%@ rip=0x%llx ud_count=%llu\n",
                         res.rawValue, exitCode, errTxt, after.rip, loadU64(dataGPA + 0xF0)), stderr)
            return 2
        }

        func checkU64(_ name: String, _ off: UInt64, _ want: UInt64) -> Bool {
            let got = loadU64(dataGPA + off)
            if got != want {
                fputs(String(format: "FAIL %@: got=0x%llx want=0x%llx\n", name, got, want), stderr)
                return false
            }
            return true
        }

        var ok = true
        ok = checkU64("T1 count", 0x00, 1) && ok
        ok = checkU64("T1 rip",   0x08, expectedRips["T1_bare"]!) && ok
        ok = checkU64("T1 cs",    0x10, 0x08) && ok
        ok = checkU64("T2 loop count", 0x18, 201) && ok
        ok = checkU64("T2 loop rip",   0x20, expectedRips["T2_loop"]!) && ok
        ok = checkU64("T3a 66 0F 0B count", 0x30, 202) && ok
        ok = checkU64("T3a 66 0F 0B rip",   0x38, expectedRips["T3a_66"]!) && ok
        ok = checkU64("T3b 48 0F 0B count", 0x48, 203) && ok
        ok = checkU64("T3b 48 0F 0B rip",   0x50, expectedRips["T3b_48"]!) && ok
        ok = checkU64("T3c F3 0F 0B count", 0x60, 204) && ok
        ok = checkU64("T3c F3 0F 0B rip",   0x68, expectedRips["T3c_F3"]!) && ok
        guard ok else { return 3 }

        // Phase 1b: 32-bit compatibility mode (CS=0x18, DS/ES/SS=0x10) UD2 in hybrid mode -> ZERO fallbacks!
        var st32 = baseState(rip: compat32GPA)
        st32.sel.0 = 0x10 // ES
        st32.sel.1 = 0x18 // CS (compat32)
        st32.sel.2 = 0x10 // SS
        st32.sel.3 = 0x10 // DS
        st32.compat = 1
        let (res32, after32, errTxt32) = runCase(st32)
        guard res32 == ENGINE_RUN_BOUNDARY && exitCode == 0 else {
            fputs(String(format: "FAIL Phase 1b (compat32): expected ENGINE_RUN_BOUNDARY(1), got res=%u exit=%u err=%@ rip=0x%llx cs=0x%x compat=%u ud_count=%llu last_rip=0x%llx last_cs=0x%llx resume=0x%llx\n",
                         res32.rawValue, exitCode, errTxt32, after32.rip, after32.sel.1, after32.compat,
                         loadU64(dataGPA + 0xF0), loadU64(dataGPA + 0xF8), loadU64(dataGPA + 0xE0), loadU64(dataGPA + 0xE8)), stderr)
            return 3
        }
        ok = checkU64("T4 compat32 count", 0xF0, 205) && ok
        ok = checkU64("T4 compat32 rip",   0xF8, expectedRips["T4_compat32"]!) && ok
        ok = checkU64("T4 compat32 cs",    0xE0, 0x18) && ok
        guard ok else { return 3 }

        // Phase 2: non-UD2 BADUD, >15B UD2, and LOCK UD2 MUST still delegate to TCG via ENGINE_RUN_FALLBACK!
        for (name, addr) in probeRips {
            let (pres, pafter, _) = runCase(baseState(rip: addr))
            if pres != ENGINE_RUN_FALLBACK || pafter.rip != addr || loadU64(dataGPA + 0xF0) != 205 {
                fputs(String(format: "FAIL %@: expected ENGINE_RUN_FALLBACK at 0x%llx (ud_count=205), got res=%u rip=0x%llx ud_count=%llu\n",
                             name, addr, pres.rawValue, pafter.rip, loadU64(dataGPA + 0xF0)), stderr)
                return 4
            }
        }

        print("PASS test-ud2-el1-delivery (205/205 EL1 UD2 traps with 0 TCG fallbacks + 4/4 oracle FB_UD preserved)")
        return 0
    }
}

exit(HvfUd2El1DeliveryTest().run())
