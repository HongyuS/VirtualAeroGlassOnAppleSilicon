// Real Apple Silicon HVF regression test for BAR4 hostmem background RAM backing,
// 4 KiB blob overlay Dekker flush, unmap fallback, unregister cleanup, and live SMP overlay:
//   T1: Non-blob BAR4 accesses run natively against Stage-2 background RAM (0 MMIO exits).
//   T2: 4 KiB-unaligned map_hostmem_blob() over a previously touched background page triggers
//       the Dekker hostmem flush and makes the blob immediately visible without guest invlpg,
//       while adjacent unmapped BAR4 pages continue hitting background RAM.
//   T3: unmap_hostmem_blob() falls back cleanly to the untouched background RAM.
//   T4: unregister_hostmem() unmaps Stage-2 background RAM so subsequent accesses trap to MMIO.
//   T5: Live SMP vCPU spinning on a cached background BAR4 page sees a concurrent 4 KiB blob
//       overlay immediately via flushAndDrainActiveVCPUs(DIRECT_FLUSH_HOSTMEM).
import CEngine
import Engine
import Foundation

final class HvfHostmemBgOverlayTest {
    nonisolated(unsafe) static var current: HvfHostmemBgOverlayTest?

    let ramBytes: UInt64 = 16 << 20
    let bar4GPA: UInt64 = CommandLine.arguments.contains("--low-bar") ? 0xe0000000 : 0x1_0000_0000
    let bar4Bytes: UInt64 = 0x20_0000     // 2 MiB
    var ram: UnsafeMutableRawPointer!
    var bgBuf: UnsafeMutableRawPointer!
    var blobBuf: UnsafeMutableRawPointer!
    var h0: OpaquePointer!
    var h1: OpaquePointer?

    var mmioReadCount = 0
    var mmioWriteCount = 0
    let mmioSentinel: UInt64 = 0x9999_8888_7777_6666

    // Fixed identity-mapped guest physical layout
    let pml4GPA: UInt64   = 0x1000
    let pdptGPA: UInt64   = 0x2000
    let pdRamGPA: UInt64  = 0x3000
    let pdBar4GPA: UInt64 = 0x4000
    let ptBar4GPA: UInt64 = 0x5000
    let gdtGPA: UInt64    = 0x6000
    let dataGPA: UInt64   = 0x7000
    let codeT1GPA: UInt64 = 0x8000
    let codeT2GPA: UInt64 = 0x9000
    let codeT3GPA: UInt64 = 0xA000
    let codeT4GPA: UInt64 = 0xB000
    let codeSmpGPA: UInt64 = 0xC000
    let stack0Top: UInt64 = 0xE000
    let stack1Top: UInt64 = 0xF000

    let bgPat0: UInt64   = 0xAAAA_AAAA_0000_0001
    let bgPat1: UInt64   = 0xBBBB_BBBB_0000_0002
    let bgPat2: UInt64   = 0xCCCC_CCCC_0000_0003
    let bgWrite1: UInt64 = 0xDEAD_BEEF_1234_5678
    let blobPat1: UInt64 = 0x1111_2222_3333_4444
    let blobPat2: UInt64 = 0x5555_6666_7777_8888
    let blobWrite1: UInt64 = 0xFEED_FACE_CAFE_BABE

    func ptr(_ gpa: UInt64) -> UnsafeMutableRawPointer { ram + Int(gpa) }
    func loadU64(_ gpa: UInt64) -> UInt64 { ptr(gpa).load(as: UInt64.self) }
    func storeU64(_ gpa: UInt64, _ v: UInt64) { ptr(gpa).storeBytes(of: v, as: UInt64.self) }

    func u32LE(_ v: UInt32) -> [UInt8] {
        [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF), UInt8((v >> 16) & 0xFF), UInt8((v >> 24) & 0xFF)]
    }
    func u64LE(_ v: UInt64) -> [UInt8] {
        (0..<8).map { UInt8((v >> ($0 * 8)) & 0xFF) }
    }
    func writeBytes(_ gpa: UInt64, _ bytes: [UInt8]) {
        bytes.withUnsafeBytes { _ = memcpy(ptr(gpa), $0.baseAddress!, $0.count) }
    }

    // movabs rbx, srcAddr; mov rax, [rbx]; mov [dstGPA], rax
    func emitReadBar4(_ code: inout [UInt8], bar4Off: UInt64, dstGPA: UInt64) {
        code += [0x48, 0xBB] + u64LE(bar4GPA + bar4Off)            // movabs rbx, bar4GPA+off
        code += [0x48, 0x8B, 0x03]                                 // mov rax, [rbx]
        code += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dstGPA))   // mov [dstGPA], rax
    }

    // movabs rbx, dstAddr; movabs rax, val; mov [rbx], rax
    func emitWriteBar4(_ code: inout [UInt8], bar4Off: UInt64, val: UInt64) {
        code += [0x48, 0xBB] + u64LE(bar4GPA + bar4Off)            // movabs rbx, bar4GPA+off
        code += [0x48, 0xB8] + u64LE(val)                          // movabs rax, val
        code += [0x48, 0x89, 0x03]                                 // mov [rbx], rax
    }

    func emitStopHlt(_ code: inout [UInt8]) {
        code += [0xFA, 0xF4]                                       // cli; hlt
    }

    func setupMemory() {
        var mem: UnsafeMutableRawPointer?
        precondition(posix_memalign(&mem, 16384, Int(ramBytes)) == 0 && mem != nil)
        ram = mem!
        memset(ram, 0, Int(ramBytes))

        var bg: UnsafeMutableRawPointer?
        precondition(posix_memalign(&bg, 16384, Int(bar4Bytes)) == 0 && bg != nil)
        bgBuf = bg!
        memset(bgBuf, 0, Int(bar4Bytes))
        bgBuf.storeBytes(of: bgPat0, toByteOffset: 0x0000, as: UInt64.self)
        bgBuf.storeBytes(of: bgPat1, toByteOffset: 0x1000, as: UInt64.self)
        bgBuf.storeBytes(of: bgPat2, toByteOffset: 0x2000, as: UInt64.self)

        var blob: UnsafeMutableRawPointer?
        precondition(posix_memalign(&blob, 16384, 16384) == 0 && blob != nil)
        blobBuf = blob!
        memset(blobBuf, 0, 16384)
        blobBuf.storeBytes(of: blobPat1, toByteOffset: 0x0000, as: UInt64.self)
        blobBuf.storeBytes(of: blobPat2, toByteOffset: 0x1000, as: UInt64.self)

        // Page tables: identity-map RAM (2 MiB pages) and either low or high BAR4 (4 KiB pages).
        storeU64(pml4GPA, pdptGPA | 0x3)
        storeU64(pdptGPA + 0 * 8, pdRamGPA | 0x3)
        storeU64(pdptGPA + ((bar4GPA >> 30) & 0x1ff) * 8, pdBar4GPA | 0x3)
        for i in 0..<8 {
            storeU64(pdRamGPA + UInt64(i * 8), UInt64(i << 21) | 0x83)
        }
        storeU64(pdBar4GPA + ((bar4GPA >> 21) & 0x1ff) * 8, ptBar4GPA | 0x3)
        for i in 0..<16 {
            storeU64(ptBar4GPA + UInt64(i * 8), (bar4GPA + UInt64(i * 0x1000)) | 0x63)
        }

        // GDT: null, 64-bit code (0x08), data (0x10)
        storeU64(gdtGPA + 0x00, 0)
        storeU64(gdtGPA + 0x08, 0x00AF_9A00_0000_FFFF)
        storeU64(gdtGPA + 0x10, 0x00CF_9200_0000_FFFF)

        // T1: Read bg[0x0000], read bg[0x1000], write bgWrite1 -> [0x1000], cli; hlt
        var c1: [UInt8] = []
        emitReadBar4(&c1, bar4Off: 0x0000, dstGPA: dataGPA + 0x00)
        emitReadBar4(&c1, bar4Off: 0x1000, dstGPA: dataGPA + 0x08)
        emitWriteBar4(&c1, bar4Off: 0x1000, val: bgWrite1)
        emitStopHlt(&c1)
        writeBytes(codeT1GPA, c1)

        // T2: After 4 KiB blob overlay at +0x1000..+0x3000 (NO invlpg!):
        //     Read [0x0000] (still bg), read [0x1000] (blob), read [0x2000] (blob), write blobWrite1 -> [0x1000]
        var c2: [UInt8] = []
        emitReadBar4(&c2, bar4Off: 0x0000, dstGPA: dataGPA + 0x10)
        emitReadBar4(&c2, bar4Off: 0x1000, dstGPA: dataGPA + 0x18)
        emitReadBar4(&c2, bar4Off: 0x2000, dstGPA: dataGPA + 0x20)
        emitWriteBar4(&c2, bar4Off: 0x1000, val: blobWrite1)
        emitStopHlt(&c2)
        writeBytes(codeT2GPA, c2)

        // T3: After blob unmap (NO invlpg!): read [0x1000] -> should fall back to bgWrite1 in bgBuf
        var c3: [UInt8] = []
        emitReadBar4(&c3, bar4Off: 0x1000, dstGPA: dataGPA + 0x28)
        emitStopHlt(&c3)
        writeBytes(codeT3GPA, c3)

        // T4: After unregister_hostmem(): read [0x1000] -> must trap to MMIO and read mmioSentinel
        var c4: [UInt8] = []
        emitReadBar4(&c4, bar4Off: 0x1000, dstGPA: dataGPA + 0x30)
        emitStopHlt(&c4)
        writeBytes(codeT4GPA, c4)

        // T5 (SMP vCPU 1):
        //   1. Read [bar4+0x1000] once (caches background PTE in vCPU 1 TLB!)
        //   2. Store 1 into [dataGPA+0x40] (signal host: background PTE cached & live)
        //   3. Spin reading [bar4+0x1000] until it equals blobPat1, then store result at [dataGPA+0x48] and cli; hlt
        var cs: [UInt8] = []
        cs += [0x48, 0xBB] + u64LE(bar4GPA + 0x1000)                  // movabs rbx, bar4+0x1000
        cs += [0x48, 0x8B, 0x03]                                      // mov rax, [rbx]
        cs += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x38)) // mov [dataGPA+0x38], rax (initial bg read)
        cs += [0x48, 0xC7, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x40)) + u32LE(1) // mov qword [dataGPA+0x40], 1
        cs += [0x48, 0xBA] + u64LE(blobPat1)                          // movabs rdx, blobPat1
        let loopStart = cs.count
        cs += [0x48, 0x8B, 0x03]                                      // mov rax, [rbx]
        cs += [0x48, 0x39, 0xD0]                                      // cmp rax, rdx
        let rel = Int8(loopStart - (cs.count + 2))
        cs += [0x75, UInt8(bitPattern: rel)]                          // jne loopStart
        cs += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x48)) // mov [dataGPA+0x48], rax
        emitStopHlt(&cs)
        writeBytes(codeSmpGPA, cs)
    }

    func makeOps() -> EngineMachineOps {
        return EngineMachineOps(
            opaque: nil,
            mmio_read: { _, gpa, size in
                guard let t = HvfHostmemBgOverlayTest.current else { return 0 }
                t.mmioReadCount += 1
                if gpa == t.bar4GPA + 0x1000 && size == 8 {
                    return t.mmioSentinel
                }
                return 0
            },
            mmio_write: { _, _, _, _ in
                HvfHostmemBgOverlayTest.current?.mmioWriteCount += 1
            },
            port_read: { _, _, _ in 0 },
            port_write: { _, _, _, _ in },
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
    }

    func initState(rip: UInt64, rsp: UInt64) -> EngineX86State {
        var st = EngineX86State()
        st.rip = rip
        st.gpr.4 = rsp
        st.cr0 = 0x8001_0033
        st.cr3 = pml4GPA
        st.cr4 = 0x620
        st.efer = 0xD01
        st.rflags = 2
        st.gdt_base = gdtGPA
        st.gdt_limit = 0x17
        st.sel.1 = 0x08
        st.sel.2 = 0x10
        st.mxcsr = 0x1F80
        st.fcw = 0x37F
        return st
    }

    func runToHlt(_ h: OpaquePointer, rip: UInt64, rsp: UInt64, label: String) -> Bool {
        var st = initState(rip: rip, rsp: rsp)
        engine_set_state(h, &st)
        let r = CEngine.engine_run(h)
        var after = EngineX86State()
        engine_get_state(h, &after)
        if r != ENGINE_RUN_FALLBACK || ptr(after.rip).load(as: UInt8.self) != 0xF4 {
            fputs(String(format: "FAIL %@ expected HLT fallback, got r=%u rip=0x%llx byte=0x%02x err=%s\n",
                         label, r.rawValue, after.rip, ptr(after.rip).load(as: UInt8.self),
                         engine_error_text(h).map { String(cString: $0) } ?? "<none>"), stderr)
            return false
        }
        return true
    }

    func run() -> Int32 {
        HvfHostmemBgOverlayTest.current = self
        setupMemory()

        var cfg = EngineConfig(
            ram_bytes: ramBytes,
            ram_host: ram,
            kernel_model: true,
            precise_flags: true,
            tso: true,
            tzcnt_lzcnt: false,
            ram_below_4g: 0,
            hybrid: true,
            x87_mode: UInt32(ENGINE_X87_MODE_BALANCED))
        var ops0 = makeOps()
        guard let created = engine_create(&cfg, &ops0) else {
            fputs("FAIL engine_create returned nil\n", stderr)
            return 1
        }
        h0 = created
        engine_prepare_count(h0, 2)
        engine_set_tsc(h0, 0, 0, 0, 1)

        guard !engine_register_hostmem(h0, 0x200000, bgBuf, bar4Bytes),
              !engine_register_hostmem(h0, 0xfee00000, bgBuf, bar4Bytes),
              !engine_register_hostmem(h0, bar4GPA + 1, bgBuf, bar4Bytes),
              !engine_register_hostmem(h0, bar4GPA, bgBuf, bar4Bytes - 1),
              !engine_register_hostmem(h0, UInt64.max - 0xfff, bgBuf, bar4Bytes) else {
            fputs("FAIL unsafe BAR4 registration accepted\n", stderr)
            return 3
        }
        let occupiedPCI: UInt64 = 0xd0000000
        guard engine_map_direct(h0, occupiedPCI, bgBuf, bar4Bytes) else {
            fputs("FAIL could not establish occupied test PCI mapping\n", stderr)
            return 4
        }
        let overlappingAccepted = engine_register_hostmem(h0, occupiedPCI, bgBuf, bar4Bytes)
        engine_unmap_direct(h0, occupiedPCI, bar4Bytes)
        guard !overlappingAccepted else {
            fputs("FAIL overlapping direct BAR4 registration accepted\n", stderr)
            return 5
        }
        print("PASS invalid/overlapping BAR4 registrations rejected")
        // Register BAR4 hostmem with demand-paged background RAM backing
        guard engine_register_hostmem(h0, bar4GPA, bgBuf, bar4Bytes) else {
            fputs("FAIL engine_register_hostmem returned false\n", stderr)
            return 2
        }

        // T1: Direct native reads/writes to unmapped BAR4 background RAM (0 MMIO exits)
        guard runToHlt(h0, rip: codeT1GPA, rsp: stack0Top, label: "T1") else { return 10 }
        let t1Read0 = loadU64(dataGPA + 0x00)
        let t1Read1 = loadU64(dataGPA + 0x08)
        let bgAfterT1 = bgBuf.load(fromByteOffset: 0x1000, as: UInt64.self)
        guard mmioReadCount == 0 && mmioWriteCount == 0 &&
              t1Read0 == bgPat0 && t1Read1 == bgPat1 && bgAfterT1 == bgWrite1 else {
            fputs(String(format: "FAIL T1 mismatch: mmio=(%d,%d) r0=0x%llx r1=0x%llx bg=0x%llx\n",
                         mmioReadCount, mmioWriteCount, t1Read0, t1Read1, bgAfterT1), stderr)
            return 11
        }
        print("PASS T1 BAR4 background RAM direct EL0 read/write (0 MMIO exits)")

        // T2: Overlay 4 KiB-unaligned blob at BAR4+0x1000..+0x3000 -> Dekker flush zaps cached bg PTE!
        guard engine_map_hostmem_blob(h0, 0x1000, blobBuf, 0x2000) else {
            fputs("FAIL T2 engine_map_hostmem_blob returned false\n", stderr)
            return 20
        }
        guard runToHlt(h0, rip: codeT2GPA, rsp: stack0Top, label: "T2") else { return 21 }
        let t2Read0 = loadU64(dataGPA + 0x10)
        let t2Read1 = loadU64(dataGPA + 0x18)
        let t2Read2 = loadU64(dataGPA + 0x20)
        let blobAfterT2 = blobBuf.load(fromByteOffset: 0x0000, as: UInt64.self)
        let bgStillUntouched = bgBuf.load(fromByteOffset: 0x1000, as: UInt64.self)
        guard mmioReadCount == 0 && mmioWriteCount == 0 &&
              t2Read0 == bgPat0 && t2Read1 == blobPat1 && t2Read2 == blobPat2 &&
              blobAfterT2 == blobWrite1 && bgStillUntouched == bgWrite1 else {
            fputs(String(format: "FAIL T2 overlay mismatch: mmio=(%d,%d) r0=0x%llx r1=0x%llx r2=0x%llx blob=0x%llx bg=0x%llx\n",
                         mmioReadCount, mmioWriteCount, t2Read0, t2Read1, t2Read2, blobAfterT2, bgStillUntouched), stderr)
            return 22
        }
        print("PASS T2 4 KiB blob overlay Dekker flush (cached bg PTE zapped, adjacent bg preserved)")

        // T3: Unmap blob -> clean fallback to untouched background RAM
        engine_unmap_hostmem_blob(h0, 0x1000, 0x2000)
        guard runToHlt(h0, rip: codeT3GPA, rsp: stack0Top, label: "T3") else { return 30 }
        let t3Read1 = loadU64(dataGPA + 0x28)
        guard mmioReadCount == 0 && mmioWriteCount == 0 && t3Read1 == bgWrite1 else {
            fputs(String(format: "FAIL T3 unmap fallback mismatch: mmio=(%d,%d) r1=0x%llx\n",
                         mmioReadCount, mmioWriteCount, t3Read1), stderr)
            return 31
        }
        print("PASS T3 blob unmap cleanly falls back to background RAM")

        // T5 (SMP live active vCPU): vCPU 1 caches bg PTE at +0x1000 and spins in EL0;
        // host overlays blobBuf concurrently and verifies vCPU 1 observes blobPat1 immediately!
        blobBuf.storeBytes(of: blobPat1, toByteOffset: 0x0000, as: UInt64.self)
        let readySem = DispatchSemaphore(value: 0)
        let doneSem = DispatchSemaphore(value: 0)
        var smpOK = false
        var smpErr = ""
        Thread.detachNewThread {
            var ops1 = self.makeOps()
            guard let sec = engine_create_secondary(self.h0, 1, &ops1) else {
                smpErr = "engine_create_secondary returned nil"
                readySem.signal()
                doneSem.signal()
                return
            }
            self.h1 = sec
            readySem.signal()
            smpOK = self.runToHlt(sec, rip: self.codeSmpGPA, rsp: self.stack1Top, label: "T5-SMP")
            doneSem.signal()
        }
        readySem.wait()
        guard smpErr.isEmpty else {
            fputs("FAIL T5 \(smpErr)\n", stderr)
            return 50
        }
        // Wait for vCPU 1 to cache the background PTE and set [dataGPA+0x40] = 1
        let spinDeadline = Date(timeIntervalSinceNow: 2.0)
        while loadU64(dataGPA + 0x40) == 0 && Date() < spinDeadline {
            usleep(100)
        }
        guard loadU64(dataGPA + 0x40) == 1 && loadU64(dataGPA + 0x38) == bgWrite1 else {
            fputs(String(format: "FAIL T5 vCPU 1 did not cache bg PTE: flag=%llu init=0x%llx\n",
                         loadU64(dataGPA + 0x40), loadU64(dataGPA + 0x38)), stderr)
            return 51
        }
        // Overlay blob while vCPU 1 is actively spinning in hv_vcpu_run()!
        guard engine_map_hostmem_blob(h0, 0x1000, blobBuf, 0x2000) else {
            fputs("FAIL T5 map_hostmem_blob returned false\n", stderr)
            return 52
        }
        guard doneSem.wait(timeout: .now() + 3.0) == .success && smpOK &&
              loadU64(dataGPA + 0x48) == blobPat1 else {
            fputs(String(format: "FAIL T5 SMP vCPU 1 did not observe blob overlay: ok=%d val=0x%llx\n",
                         smpOK ? 1 : 0, loadU64(dataGPA + 0x48)), stderr)
            return 53
        }
        engine_unmap_hostmem_blob(h0, 0x1000, 0x2000)
        print("PASS T5 SMP live active vCPU observes concurrent 4 KiB blob overlay via Dekker flush")

        // T4: Unregister hostmem -> Stage-2 background unmapped, access traps to MMIO
        engine_unregister_hostmem(h0, bar4GPA, bar4Bytes)
        guard runToHlt(h0, rip: codeT4GPA, rsp: stack0Top, label: "T4") else { return 40 }
        let t4Read1 = loadU64(dataGPA + 0x30)
        guard mmioReadCount >= 1 && t4Read1 == mmioSentinel else {
            fputs(String(format: "FAIL T4 expected MMIO trap after unregister, got mmioRead=%d val=0x%llx\n",
                         mmioReadCount, t4Read1), stderr)
            return 41
        }
        print("PASS T4 unregister_hostmem() unmaps Stage-2 background RAM cleanly (MMIO trap verified)")

        if let h1 { engine_destroy(h1) }
        engine_destroy(h0)
        free(blobBuf)
        free(bgBuf)
        free(ram)
        return 0
    }
}

exit(HvfHostmemBgOverlayTest().run())
