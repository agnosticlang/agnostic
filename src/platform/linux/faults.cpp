// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "platform/linux/platform.hpp"

namespace {

constexpr long SYS_rt_sigaction = 13;
constexpr long SYS_sigaltstack = 131;
constexpr long kSigsegv = 11;
constexpr uint64_t kSaSiginfo = 0x00000004;
constexpr uint64_t kSaRestorer = 0x04000000;
constexpr uint64_t kSaOnStack = 0x08000000;
constexpr uint64_t kSignalStackSize = 65536;
constexpr uint64_t kFaultAddressOffset = 16;
constexpr uint64_t kStackPointerOffset = 160;
constexpr uint64_t kBelowStackPointer = 4096;
constexpr uint64_t kAboveStackPointer = 1 << 20;

struct KernelSigaction {
    void (*handler)(int, const char*, const char*);
    uint64_t flags;
    void (*restorer)();
    uint64_t mask;
};

struct SignalStack {
    void* base;
    int32_t flags;
    uint64_t size;
};

alignas(16) char signalStack[kSignalStackSize];

long syscall4(long n, long a1, long a2, long a3, long a4) {
    long ret;
    register long r10 asm("r10") = a4;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}

uint64_t wordAt(const char* base, uint64_t offset) { return *reinterpret_cast<const uint64_t*>(base + offset); }

void reportFault(int, const char* info, const char* context) {
    uint64_t address = wordAt(info, kFaultAddressOffset);
    uint64_t stackPointer = wordAt(context, kStackPointerOffset);
    if (address + kBelowStackPointer >= stackPointer && address < stackPointer + kAboveStackPointer) {
        constexpr char message[] = "fatal error: stack overflow (is a recursion too deep?)\n";
        agn::platform::writeFd(2, message, sizeof(message) - 1);
    } else {
        constexpr char message[] = "fatal error: invalid memory access\n";
        agn::platform::writeFd(2, message, sizeof(message) - 1);
    }
    agn::platform::exitProcess(2);
}

void unusedRestorer() {}

} // namespace

extern "C" void agn_install_fault_handler() {
    SignalStack stack{signalStack, 0, kSignalStackSize};
    syscall4(SYS_sigaltstack, reinterpret_cast<long>(&stack), 0, 0, 0);
    KernelSigaction action{reportFault, kSaSiginfo | kSaRestorer | kSaOnStack, unusedRestorer, 0};
    syscall4(SYS_rt_sigaction, kSigsegv, reinterpret_cast<long>(&action), 0, sizeof(action.mask));
}
