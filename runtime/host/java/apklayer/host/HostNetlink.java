package apklayer.host;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static java.lang.foreign.ValueLayout.JAVA_SHORT;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.nio.charset.StandardCharsets;

/**
 * A netlink socket of the JVM's own, read on the watcher's thread (FFM, libc's socket/bind/recv): the host's route, address and link changes
 * (NETLINK_ROUTE, what `ip monitor route address link` printed) and the kernel's uevents (NETLINK_KOBJECT_UEVENT, `udevadm monitor`'s). Each app JVM
 * started both tools as children (PERF-REVIEW-2026-12-06, memory: two more processes per JVM, three in the hub); the callers fall back to them when
 * {@link #open} fails.
 */
final class HostNetlink {

    static final int ROUTE = 0, KOBJECT_UEVENT = 15;
    /** RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_IFADDR | RTMGRP_IPV6_ROUTE */
    static final int ROUTE_GROUPS = 0x1 | 0x10 | 0x40 | 0x100 | 0x400;
    /** the kernel's uevents (udev's own rebroadcast is group 2) */
    static final int UEVENT_KERNEL = 1;
    private static final int AF_NETLINK = 16, SOCK_RAW = 3, SOCK_CLOEXEC = 0x80000, MSG_DONTWAIT = 0x40;

    private static MethodHandle socket, bind, recv, close;

    private static synchronized boolean linked() {
        if (recv != null) return true;
        try {
            Linker linker = Linker.nativeLinker();
            var libc = linker.defaultLookup();
            socket = linker.downcallHandle(libc.find("socket").orElseThrow(), FunctionDescriptor.of(JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT));
            bind = linker.downcallHandle(libc.find("bind").orElseThrow(), FunctionDescriptor.of(JAVA_INT, JAVA_INT, ADDRESS, JAVA_INT));
            close = linker.downcallHandle(libc.find("close").orElseThrow(), FunctionDescriptor.of(JAVA_INT, JAVA_INT));
            recv = linker.downcallHandle(libc.find("recv").orElseThrow(), FunctionDescriptor.of(JAVA_LONG, JAVA_INT, ADDRESS, JAVA_LONG, JAVA_INT));
            return true;
        } catch (Throwable unavailable) {  // no native access (--enable-native-access) or no such symbol
            System.out.println("[apklayer] netlink: " + unavailable);
            return false;
        }
    }

    private final int fd;
    private final MemorySegment buffer = Arena.ofAuto().allocate(16384);  // a uevent is at most 8 KB; a longer route message is cut, all the same to a watcher
    private int failures;

    private HostNetlink(int fd) { this.fd = fd; }

    /** A socket of {@code protocol} that receives {@code groups}; null when there is none (the caller starts the command-line tool instead). */
    static HostNetlink open(int protocol, int groups) {
        if (!linked()) return null;
        try (Arena arena = Arena.ofConfined()) {
            int fd = (int) socket.invokeExact(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, protocol);
            if (fd < 0) return null;
            MemorySegment address = arena.allocate(12);  // struct sockaddr_nl: family, pad, pid (0: the kernel picks), groups
            address.set(JAVA_SHORT, 0, (short) AF_NETLINK);
            address.set(JAVA_INT, 8, groups);
            if ((int) bind.invokeExact(fd, address, 12) != 0) { int ignored = (int) close.invokeExact(fd); return null; }
            return new HostNetlink(fd);
        } catch (Throwable failed) {
            return null;
        }
    }

    /**
     * Waits for the next message and returns it as text (uevents: "ACTION@devpath" and KEY=value fields, NUL-separated); "" when a receive failed (a
     * full socket buffer, ENOBUFS: events were lost, the state is worth reading again); null once the socket keeps failing (the watcher ends).
     */
    String next() {
        long n;
        try { n = (long) recv.invokeExact(fd, buffer, buffer.byteSize(), 0); } catch (Throwable t) { return null; }
        if (n > 0) { failures = 0; return new String(buffer.asSlice(0, n).toArray(JAVA_BYTE), StandardCharsets.ISO_8859_1); }
        return ++failures > 100 ? null : "";
    }

    /** Reads what has arrived meanwhile without waiting (the rest of a burst). */
    void drain() {
        try {
            for (int i = 0; i < 1000 && (long) recv.invokeExact(fd, buffer, buffer.byteSize(), MSG_DONTWAIT) > 0; i++) {}
        } catch (Throwable ignored) { /* the next wait sees it */ }
    }
}
