// Real Apple Silicon HVF regression test for multiple/redundant REX prefixes,
// legacy-prefix-after-REX cancellation, REX-before-VEX #UD, and 32-bit compatibility RDRAND.
// Exercises compiled monitor.macho + libEngine.a directly on HVF with ZERO OP_BAD stops
// (exiting cleanly via port 0xF4).
import CEngine
import Engine
import Foundation

final class HvfRexCompatRdrandTest {
    nonisolated(unsafe) static var current: HvfRexCompatRdrandTest?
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
    let stackTop: UInt64     = 0xD000

    func ptr(_ gpa: UInt64) -> UnsafeMutableRawPointer { ram + Int(gpa) }
    func loadU32(_ gpa: UInt64) -> UInt32 { ptr(gpa).load(as: UInt32.self) }
    func loadU64(_ gpa: UInt64) -> UInt64 { ptr(gpa).load(as: UInt64.self) }
    func storeU32(_ gpa: UInt64, _ v: UInt32) { ptr(gpa).storeBytes(of: v, as: UInt32.self) }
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

    func emitStoreU64(_ code: inout [UInt8], regMovToRax: [UInt8], dstGPA: UInt64) {
        code += regMovToRax
        code += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dstGPA)) // mov [disp32], rax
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

        // GDT: 0x00 null, 0x08 64-bit code, 0x10 data, 0x18 32-bit compatibility code (D=1, L=0)
        storeU64(gdtGPA + 0x00, 0)
        storeU64(gdtGPA + 0x08, 0x00AF_9A00_0000_FFFF)
        storeU64(gdtGPA + 0x10, 0x00CF_9200_0000_FFFF)
        storeU64(gdtGPA + 0x18, 0x00CF_9A00_0000_FFFF)

        // IDT vector 6 (#UD):
        //   push rax
        //   inc qword [dataGPA + 0xF0]          ; ud_count++
        //   mov rax, [rsp + 8]                  ; faulting RIP
        //   mov [dataGPA + 0xF8], rax           ; last_ud_rip
        //   mov rax, [dataGPA + 0xE8]           ; resume RIP set by test
        //   mov [rsp + 8], rax                  ; overwrite saved RIP
        //   pop rax
        //   iretq
        installIdtGate(vector: 6, handler: udHandlerGPA)
        var udh: [UInt8] = []
        udh += [0x50]                                                   // push rax
        udh += [0x48, 0xFF, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF0)) // inc qword [ud_count]
        udh += [0x48, 0x8B, 0x44, 0x24, 0x08]                           // mov rax, [rsp+8]
        udh += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF8)) // mov [last_ud_rip], rax
        udh += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xE8)) // mov rax, [resume_rip]
        udh += [0x48, 0x89, 0x44, 0x24, 0x08]                           // mov [rsp+8], rax
        udh += [0x58]                                                   // pop rax
        udh += [0x48, 0xCF]                                             // iretq
        writeBytes(udHandlerGPA, udh)

        // ---- Build 64-bit test sequence at code64GPA ----
        // Result layout at dataGPA:
        //   +0x00: 48 41 FF E2 (jmp r10) reached marker (expect 0x1111_2222_3333_4444)
        //   +0x08: 48 41 FF E1 (jmp r9) reached marker (expect 0x5555_6666_7777_8888)
        //   +0x10: 48 41 89 C0 (last REX=0x41 -> mov r8d, eax -> r8 zero-extended!)
        //   +0x18: 41 48 89 D8 (last REX=0x48 -> mov rax, rbx 64-bit, r8 untouched)
        //   +0x20: 48 40 88 E0 (last REX=0x40 -> mov al, spl, NOT ah)
        //   +0x28: 48 2E 89 D8 (legacy 2E cancels REX.W -> mov eax, ebx 32-bit zero-ext)
        //   +0x30: 41 2E 89 D8 (legacy 2E cancels REX.B -> mov eax, ebx; r8 untouched) -> store r8
        //   +0x38: 40 66 89 D8 (legacy 66 cancels REX -> mov ax, bx 16-bit preserving high 48b)
        //   +0x40: 40 2E 88 E0 (legacy 2E cancels REX -> mov al, ah, NOT spl)
        //   +0x48: 48 48 48 48 49 FF D2 (5 REX + call r10) reached marker
        //   +0x50..+0x68: #UD counts after each of 4 REX-before-VEX probes (expect 1, 2, 3, 4)
        //   +0x70..+0xA0: 32-bit compatibility mode RDRAND results
        var c: [UInt8] = []

        // T1: 48 41 FF E2 (jmp r10)
        //   lea r10, [rip + disp] -> jump over a poisoned store to target
        let t1TargetPlaceholder = c.count
        c += [0x4C, 0x8D, 0x15, 0, 0, 0, 0]       // lea r10, [rip + disp]
        c += [0x48, 0x41, 0xFF, 0xE2]             // REX.W REX.B jmp r10 (exact y-cruncher bytes!)
        c += [0xFA, 0xF4]                         // trap if jmp didn't transfer
        let t1TargetOff = c.count
        let t1Disp = Int32(t1TargetOff - (t1TargetPlaceholder + 7))
        for i in 0..<4 { c[t1TargetPlaceholder + 3 + i] = u32LE(UInt32(bitPattern: t1Disp))[i] }
        c += [0x48, 0xB8] + u64LE(0x1111_2222_3333_4444)
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x00))

        // T2: 48 41 FF E1 (jmp r9)
        let t2TargetPlaceholder = c.count
        c += [0x4C, 0x8D, 0x0D, 0, 0, 0, 0]       // lea r9, [rip + disp]
        c += [0x48, 0x41, 0xFF, 0xE1]             // REX.W REX.B jmp r9 (exact y-cruncher bytes!)
        c += [0xFA, 0xF4]
        let t2TargetOff = c.count
        let t2Disp = Int32(t2TargetOff - (t2TargetPlaceholder + 7))
        for i in 0..<4 { c[t2TargetPlaceholder + 3 + i] = u32LE(UInt32(bitPattern: t2Disp))[i] }
        c += [0x48, 0xB8] + u64LE(0x5555_6666_7777_8888)
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x08))

        // T3: 48 41 89 C0 -> last REX is 0x41 (W=0, B=1) -> mov r8d, eax (zero-extends upper 32b of r8!)
        c += [0x49, 0xB8] + u64LE(0xAAAA_BBBB_CCCC_DDDD) // mov r8, 0xAAAABBBBCCCCDDDD
        c += [0x48, 0xB8] + u64LE(0x1234_5678_9ABC_DEF0) // mov rax, ...
        c += [0x48, 0x41, 0x89, 0xC0]                    // REX.W REX.B mov r8d, eax -> r8 = 0x00000000_9ABCDEF0
        c += [0x4C, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x10)) // mov [data+0x10], r8

        // T4: 41 48 89 D8 -> last REX is 0x48 (W=1, B=0) -> mov rax, rbx (64-bit, r8 untouched!)
        c += [0x48, 0xB8] + u64LE(0xFFFF_FFFF_0000_0000) // mov rax, ...
        c += [0x48, 0xBB] + u64LE(0xDEAD_BEEF_CAFE_BABE) // mov rbx, ...
        c += [0x41, 0x48, 0x89, 0xD8]                    // REX.B REX.W mov rax, rbx
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x18))

        // T5: 48 40 88 E0 -> last REX is 0x40 (has_rex=true, W=0) -> mov al, spl (low byte of rsp=0xD000 -> 0x00, NOT ah=0x77!)
        c += [0x48, 0xB8] + u64LE(0x1122_3344_5566_7788) // ah=0x77, al=0x88; rsp=0xD000 (spl=0x00)
        c += [0x48, 0x40, 0x88, 0xE0]                    // REX.W REX mov al, spl -> rax = 0x1122334455667700
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x20))

        // T6: 48 2E 89 D8 -> legacy 2E after REX.W cancels REX.W -> mov eax, ebx (32-bit zero-ext!)
        c += [0x48, 0xB8] + u64LE(0xFFFF_FFFF_1111_1111)
        c += [0x48, 0xBB] + u64LE(0xAAAA_BBBB_1234_5678)
        c += [0x48, 0x2E, 0x89, 0xD8]                    // mov eax, ebx -> rax = 0x00000000_12345678
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x28))

        // T7: 41 2E 89 D8 -> legacy 2E cancels REX.B -> writes eax, leaves r8 untouched!
        c += [0x49, 0xB8] + u64LE(0x9999_8888_7777_6666)
        c += [0x41, 0x2E, 0x89, 0xD8]                    // mov eax, ebx (r8 stays 0x9999888877776666)
        c += [0x4C, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x30))

        // T8: 40 66 89 D8 -> legacy 66 cancels REX -> mov ax, bx (16-bit, preserves upper 48b of rax!)
        c += [0x48, 0xB8] + u64LE(0xFEDC_BA98_7654_0000)
        c += [0x48, 0xBB] + u64LE(0x1111_2222_3333_4321)
        c += [0x40, 0x66, 0x89, 0xD8]                    // mov ax, bx -> rax = 0xFEDCBA9876544321
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x38))

        // T9: 40 2E 88 E0 -> legacy 2E cancels REX (has_rex=false) -> mov al, ah (ah=0x77 -> al=0x77, NOT spl=0x00!)
        c += [0x48, 0xB8] + u64LE(0x1122_3344_5566_7788) // ah=0x77, al=0x88
        c += [0x40, 0x2E, 0x88, 0xE0]                    // mov al, ah -> rax = 0x1122334455667777
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x40))

        // T10: 48 48 48 48 49 FF D2 (5 REX prefixes + call r10 -> subroutine returns 0xCAFE_0001_BEEF_0002 in rax)
        let t10Lea = c.count
        c += [0x4C, 0x8D, 0x15, 0, 0, 0, 0]       // lea r10, [rip + disp] -> sub
        c += [0x48, 0x48, 0x48, 0x48, 0x49, 0xFF, 0xD2] // 5x REX + call r10
        c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x48))
        let t10Skip = c.count
        c += [0xEB, 0]                             // jmp short after_sub
        let t10SubOff = c.count
        let t10Disp = Int32(t10SubOff - (t10Lea + 7))
        for i in 0..<4 { c[t10Lea + 3 + i] = u32LE(UInt32(bitPattern: t10Disp))[i] }
        c += [0x48, 0xB8] + u64LE(0xCAFE_0001_BEEF_0002)
        c += [0xC3]                                // ret
        c[t10Skip + 1] = UInt8(c.count - (t10Skip + 2))

        // T11..T14: REX before VEX MUST raise #UD (caught by IDT vector 6)
        let udProbes: [([UInt8], UInt64)] = [
            ([0x40, 0xC5, 0xF8, 0x77],                   dataGPA + 0x50), // REX + vzeroupper
            ([0x48, 0x41, 0xC5, 0xF8, 0x77],             dataGPA + 0x58), // double REX + vzeroupper
            ([0x40, 0x2E, 0xC5, 0xF8, 0x77],             dataGPA + 0x60), // REX + 2E + vzeroupper (any_rex)
            ([0x40, 0xC4, 0xE2, 0x7D, 0x58, 0xC0],       dataGPA + 0x68), // REX + 3-byte VEX vpbroadcastd
        ]
        for (probe, dst) in udProbes {
            let leaPos = c.count
            c += [0x48, 0x8D, 0x05, 0, 0, 0, 0]          // lea rax, [rip + disp] -> after_probe
            c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xE8)) // mov [resume_rip], rax
            c += probe
            let afterProbe = c.count
            let d = Int32(afterProbe - (leaPos + 7))
            for i in 0..<4 { c[leaPos + 3 + i] = u32LE(UInt32(bitPattern: d))[i] }
            c += [0x48, 0x8B, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0xF0)) // mov rax, [ud_count]
            c += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dst))
        }

        // T15: Enter 32-bit compatibility mode (CS = 0x18) via iretq to compat32GPA
        c += [0x6A, 0x10]                                 // push 0x10 (SS)
        c += [0x68] + u32LE(UInt32(stackTop - 0x100))     // push RSP
        c += [0x6A, 0x02]                                 // push 0x02 (RFLAGS)
        c += [0x6A, 0x18]                                 // push 0x18 (CS32)
        c += [0x68] + u32LE(UInt32(compat32GPA))          // push compat32GPA
        c += [0x48, 0xCF]                                 // iretq
        writeBytes(code64GPA, c)

        // ---- Build 32-bit compatibility mode code at compat32GPA ----
        // Tests:
        //   1. 0F C7 F6 (rdrand esi) -> store esi at +0x70, masked arith flags at +0x74
        //   2. 0F C7 F2 (rdrand edx) -> store edx at +0x78, masked arith flags at +0x7C
        //   3. 66 0F C7 F6 (rdrand si) with esi=0xA55A_0000 -> store esi at +0x80 (high16 MUST stay 0xA55A!), flags at +0x84
        //   4. 80-iteration loop of 0F C7 F6 (forces SVC_RDRAND refill past 64-entry buffer!):
        //      accumulate bitwise OR at +0x88, AND at +0x8C, flag-fail count at +0x90, iterations at +0x94
        //   5. Far jump 0x08:resume64GPA back to 64-bit mode!
        var c32: [UInt8] = []
        // Seed arithmetic flags to all-set-wrong (OF/SF/ZF/AF/PF = 1, CF = 0) before each rdrand via push/popfd
        let badFlags: UInt32 = 0x08D4 // OF(11)=1, SF(7)=1, ZF(6)=1, AF(4)=1, PF(2)=1, CF(0)=0
        let arithMask: UInt32 = 0x08D5 // OF|SF|ZF|AF|PF|CF (expect 0x0001: only CF=1!)

        // 1. rdrand esi (0F C7 F6)
        c32 += [0x68] + u32LE(badFlags | 2)               // push badFlags|2
        c32 += [0x9D]                                     // popfd
        c32 += [0xBE] + u32LE(0xDEAD_BEEF)                // mov esi, 0xDEADBEEF
        c32 += [0x0F, 0xC7, 0xF6]                         // rdrand esi
        c32 += [0x9C, 0x58]                               // pushfd; pop eax
        c32 += [0x25] + u32LE(arithMask)                  // and eax, arithMask
        c32 += [0x89, 0x35] + u32LE(UInt32(dataGPA + 0x70)) // mov [data+0x70], esi
        c32 += [0xA3] + u32LE(UInt32(dataGPA + 0x74))       // mov [data+0x74], eax

        // 2. rdrand edx (0F C7 F2)
        c32 += [0x68] + u32LE(badFlags | 2)
        c32 += [0x9D]
        c32 += [0xBA] + u32LE(0xCAFE_BABE)                // mov edx, 0xCAFEBABE
        c32 += [0x0F, 0xC7, 0xF2]                         // rdrand edx
        c32 += [0x9C, 0x58]
        c32 += [0x25] + u32LE(arithMask)
        c32 += [0x89, 0x15] + u32LE(UInt32(dataGPA + 0x78)) // mov [data+0x78], edx
        c32 += [0xA3] + u32LE(UInt32(dataGPA + 0x7C))       // mov [data+0x7C], eax

        // 3. 16-bit rdrand si (66 0F C7 F6) preserves upper 16 bits of esi
        c32 += [0x68] + u32LE(badFlags | 2)
        c32 += [0x9D]
        c32 += [0xBE] + u32LE(0xA55A_0000)                // mov esi, 0xA55A0000
        c32 += [0x66, 0x0F, 0xC7, 0xF6]                   // rdrand si
        c32 += [0x9C, 0x58]
        c32 += [0x25] + u32LE(arithMask)
        c32 += [0x89, 0x35] + u32LE(UInt32(dataGPA + 0x80)) // mov [data+0x80], esi
        c32 += [0xA3] + u32LE(UInt32(dataGPA + 0x84))       // mov [data+0x84], eax

        // 4. 80-draw loop (ebx=or_acc=0, edi=and_acc=0xFFFFFFFF, ebp=flag_errs=0, ecx=80)
        c32 += [0x31, 0xDB]                               // xor ebx, ebx
        c32 += [0xBF] + u32LE(0xFFFF_FFFF)                // mov edi, 0xFFFFFFFF
        c32 += [0x31, 0xED]                               // xor ebp, ebp
        c32 += [0xB9] + u32LE(80)                         // mov ecx, 80
        let loopTop = c32.count
        c32 += [0x0F, 0xC7, 0xF6]                         // rdrand esi
        c32 += [0x9C, 0x58]                               // pushfd; pop eax
        c32 += [0x25] + u32LE(arithMask)                  // and eax, arithMask
        c32 += [0x83, 0xF8, 0x01]                         // cmp eax, 1
        c32 += [0x74, 0x01]                               // je +1
        c32 += [0x45]                                     // inc ebp (32-bit single-byte inc!)
        c32 += [0x09, 0xF3]                               // or ebx, esi
        c32 += [0x21, 0xF7]                               // and edi, esi
        c32 += [0x49]                                     // dec ecx (32-bit single-byte dec!)
        let rel = Int8(loopTop - (c32.count + 2))
        c32 += [0x75, UInt8(bitPattern: rel)]             // jnz loopTop
        c32 += [0x89, 0x1D] + u32LE(UInt32(dataGPA + 0x88)) // mov [data+0x88], ebx (or_acc)
        c32 += [0x89, 0x3D] + u32LE(UInt32(dataGPA + 0x8C)) // mov [data+0x8C], edi (and_acc)
        c32 += [0x89, 0x2D] + u32LE(UInt32(dataGPA + 0x90)) // mov [data+0x90], ebp (flag_errs)

        // 5. Far jump back to 64-bit CS = 0x08 at resume64GPA: EA <imm32> <imm16>
        c32 += [0xEA] + u32LE(UInt32(resume64GPA)) + u16LE(0x0008)
        writeBytes(compat32GPA, c32)

        // 64-bit landing pad: store completion magic + exit via port 0xF4
        var r64: [UInt8] = []
        r64 += [0x48, 0xB8] + u64LE(0x00C0_FFEE_2026_1222)
        r64 += [0x48, 0x89, 0x04, 0x25] + u32LE(UInt32(dataGPA + 0x98))
        r64 += [0xB0, 0x00, 0xE6, 0xF4] // mov al, 0; out 0xF4, al
        writeBytes(resume64GPA, r64)
    }

    func run() -> Int32 {
        HvfRexCompatRdrandTest.current = self
        setupMemory()
        var cfg = EngineConfig(
            ram_bytes: ramBytes,
            ram_host: ram,
            kernel_model: true,
            precise_flags: true,
            tso: true,
            tzcnt_lzcnt: true,
            ram_below_4g: 0,
            hybrid: false,
            x87_mode: UInt32(ENGINE_X87_MODE_BALANCED))
        var ops = EngineMachineOps(
            opaque: nil,
            mmio_read: { _, _, _ in 0 },
            mmio_write: { _, _, _, _ in },
            port_read: { _, _, _ in 0 },
            port_write: { _, port, size, val in
                guard let t = HvfRexCompatRdrandTest.current else { return }
                if port == 0xF4 {
                    t.exitCode = size == 1 ? (val & 0xFF) : val
                    if let h = t.engineHandle { engine_request_exit(h) }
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
            engine_destroy(h)
            free(ram)
        }

        var st = EngineX86State()
        st.rip = code64GPA
        st.gpr.4 = stackTop
        st.cr0 = 0x8001_0033
        st.cr3 = pml4GPA
        st.cr4 = 0x40620 // PAE | OSFXSR | OSXMMEXCPT | OSXSAVE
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
        engine_set_state(h, &st)

        let res: EngineRunResult = CEngine.engine_run(h)
        var after = EngineX86State()
        engine_get_state(h, &after)

        // MUST run straight through natively in EL0/EL1 with ZERO OP_BAD stops until port 0xF4 exit!
        guard res == ENGINE_RUN_EXIT && exitCode == 0 else {
            let errTxt = engine_error_text(h).map { String(cString: $0) } ?? "<none>"
            let stopByte = ptr(after.rip).load(as: UInt8.self)
            fputs(String(format: "FAIL: unexpected stop res=%u exit=%u err=%@ rip=0x%llx byte=0x%02x ud_count=%llu last_ud=0x%llx\n",
                         res.rawValue, exitCode, errTxt, after.rip, stopByte, loadU64(dataGPA + 0xF0), loadU64(dataGPA + 0xF8)), stderr)
            return 2
        }

        func checkU64(_ name: String, _ off: UInt64, _ want: UInt64) -> Bool {
            let got = loadU64(dataGPA + off)
            if got != want {
                fputs(String(format: "FAIL %@: got=0x%016llx want=0x%016llx\n", name, got, want), stderr)
                return false
            }
            return true
        }
        func checkU32(_ name: String, _ off: UInt64, _ want: UInt32) -> Bool {
            let got = loadU32(dataGPA + off)
            if got != want {
                fputs(String(format: "FAIL %@: got=0x%08x want=0x%08x\n", name, got, want), stderr)
                return false
            }
            return true
        }

        var ok = true
        ok = checkU64("T1 48 41 FF E2 (jmp r10)", 0x00, 0x1111_2222_3333_4444) && ok
        ok = checkU64("T2 48 41 FF E1 (jmp r9)",  0x08, 0x5555_6666_7777_8888) && ok
        ok = checkU64("T3 48 41 89 C0 (mov r8d,eax)", 0x10, 0x0000_0000_9ABC_DEF0) && ok
        ok = checkU64("T4 41 48 89 D8 (mov rax,rbx)", 0x18, 0xDEAD_BEEF_CAFE_BABE) && ok
        ok = checkU64("T5 48 40 88 E0 (mov al,spl)",  0x20, 0x1122_3344_5566_7700) && ok
        ok = checkU64("T6 48 2E 89 D8 (legacy cancels REX.W)", 0x28, 0x0000_0000_1234_5678) && ok
        ok = checkU64("T7 41 2E 89 D8 (legacy cancels REX.B)", 0x30, 0x9999_8888_7777_6666) && ok
        ok = checkU64("T8 40 66 89 D8 (legacy 66 cancels REX)", 0x38, 0xFEDC_BA98_7654_4321) && ok
        ok = checkU64("T9 40 2E 88 E0 (legacy cancels has_rex -> ah)", 0x40, 0x1122_3344_5566_7777) && ok
        ok = checkU64("T10 5x REX + call r10", 0x48, 0xCAFE_0001_BEEF_0002) && ok
        ok = checkU64("T11 40 C5 F8 77 (#UD)", 0x50, 1) && ok
        ok = checkU64("T12 48 41 C5 F8 77 (#UD)", 0x58, 2) && ok
        ok = checkU64("T13 40 2E C5 F8 77 (any_rex #UD)", 0x60, 3) && ok
        ok = checkU64("T14 40 C4 E2 7D 58 C0 (#UD)", 0x68, 4) && ok
        ok = checkU32("T15a compat32 rdrand esi flags", 0x74, 1) && ok
        ok = checkU32("T15b compat32 rdrand edx flags", 0x7C, 1) && ok
        ok = checkU32("T15c compat32 rdrand si flags",  0x84, 1) && ok
        let siVal = loadU32(dataGPA + 0x80)
        if (siVal >> 16) != 0xA55A {
            fputs(String(format: "FAIL T15c compat32 rdrand si clobbered upper 16 bits: got=0x%08x\n", siVal), stderr)
            ok = false
        }
        let orAcc = loadU32(dataGPA + 0x88)
        let andAcc = loadU32(dataGPA + 0x8C)
        let flagErrs = loadU32(dataGPA + 0x90)
        if flagErrs != 0 || orAcc == 0 || orAcc == andAcc {
            fputs(String(format: "FAIL T15d compat32 80x rdrand loop: or=0x%08x and=0x%08x flagErrs=%u\n", orAcc, andAcc, flagErrs), stderr)
            ok = false
        }
        ok = checkU64("T15e return to 64-bit mode", 0x98, 0x00C0_FFEE_2026_1222) && ok
        guard ok else { return 3 }

        print(String(format: "PASS test-rex-compat-rdrand (15/15 checks, 0 fallbacks, ud=%llu, rdrand32_or=0x%08x and=0x%08x)",
                     loadU64(dataGPA + 0xF0), orAcc, andAcc))
        return 0
    }
}

exit(HvfRexCompatRdrandTest().run())
