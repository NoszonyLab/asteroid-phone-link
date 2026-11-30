// SPDX-License-Identifier: GPL-3.0-or-later
// AsteroidOSSync's proxy on a PC, over the unix socket of phone-linkd-test.
// Built with the classes of org.asteroidos.sync.internet, see run.py.

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.net.SocketException;
import java.net.StandardProtocolFamily;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.SocketChannel;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicLong;
import java.nio.channels.ServerSocketChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import org.asteroidos.sync.internet.FastPath;
import org.asteroidos.sync.internet.AddressPolicy;
import org.asteroidos.sync.internet.InternetProxy;
import org.asteroidos.sync.internet.Transport;
import org.asteroidos.sync.internet.Uplink;

public class FakePhone {
    static volatile InternetProxy current;
    static volatile boolean online = true, saving, fastOff;
    static int channel;

    static synchronized void say(String s) {
        System.out.println(s);
        System.out.flush();
    }

    static Transport transport(String path) throws IOException {
        SocketChannel ch = SocketChannel.open(StandardProtocolFamily.UNIX);
        ch.connect(UnixDomainSocketAddress.of(path));
        return transport(ch);
    }

    static Transport transport(SocketChannel ch) {
        return new Transport() {
            @Override public int read(byte[] buf) throws IOException { return ch.read(ByteBuffer.wrap(buf)); }
            @Override public void write(byte[] data) throws IOException {
                ByteBuffer b = ByteBuffer.wrap(data);
                while (b.hasRemaining()) ch.write(b);
            }
            @Override public int mtu() { return 2048; }
            @Override public void close() throws IOException { ch.close(); }
        };
    }

    static FastPath fastPath(String path) {
        return new FastPath() {
            private ServerSocketChannel server;

            @Override public boolean isAllowed() { return path != null && !fastOff; }
            @Override public boolean isPowerSaving() { return saving; }
            @Override public synchronized boolean open(Listener listener) {
                close();
                try {
                    Files.deleteIfExists(Path.of(path));
                    ServerSocketChannel s = ServerSocketChannel.open(StandardProtocolFamily.UNIX);
                    s.bind(UnixDomainSocketAddress.of(path));
                    server = s;
                    Thread t = new Thread(() -> {
                        try {
                            while (true) listener.onAccepted(transport(s.accept()));
                        } catch (IOException ignored) {
                        }
                    });
                    t.setDaemon(true);
                    t.start();
                    return true;
                } catch (IOException e) {
                    return false;
                }
            }

            @Override public int channel() { return channel; }
            @Override public synchronized void close() {
                try {
                    if (server != null) server.close();
                    server = null;
                    Files.deleteIfExists(Path.of(path));
                } catch (IOException ignored) {
                }
            }
        };
    }

    static Uplink uplink(String dns, long limit) {
        AtomicLong spent = new AtomicLong();
        return new Uplink() {
            @Override public boolean isOnline() { return online; }
            @Override public boolean isMetered() { return limit >= 0; }
            @Override public long remaining() { return limit - spent.get(); }
            @Override public void used(int bytes, boolean metered) { spent.addAndGet(bytes); }
            @Override public void resolve(byte[] query, Answer answer) {
                Thread t = new Thread(() -> {
                    byte[] a = null;
                    try (DatagramSocket s = new DatagramSocket()) {
                        s.setSoTimeout(5000);
                        s.send(new DatagramPacket(query, query.length, InetAddress.getByName(dns), 53));
                        DatagramPacket p = new DatagramPacket(new byte[4096], 4096);
                        s.receive(p);
                        a = Arrays.copyOf(p.getData(), p.getLength());
                    } catch (IOException ignored) {
                    }
                    answer.onAnswer(a);
                });
                t.setDaemon(true);
                t.start();
            }
        };
    }

    public static void main(String[] argv) throws Exception {
        List<String> args = Arrays.asList(argv);
        String socket = args.get(args.indexOf("--socket") + 1);
        String dns = args.get(args.indexOf("--dns") + 1);
        long limit = args.contains("--limit") ? Long.parseLong(args.get(args.indexOf("--limit") + 1)) : -1;
        boolean again = args.contains("--reconnect"), lan = args.contains("--lan");
        channel = args.contains("--channel") ? Integer.parseInt(args.get(args.indexOf("--channel") + 1)) : 0;
        Uplink uplink = uplink(dns, limit);
        FastPath fast = args.contains("--fast") ? fastPath(args.get(args.indexOf("--fast") + 1)) : null;
        AddressPolicy policy = new AddressPolicy(new AddressPolicy.Settings() {
            @Override public boolean allowLan() { return lan; }
            @Override public boolean isOwn(InetAddress a) {
                try {
                    return NetworkInterface.getByInetAddress(a) != null;
                } catch (SocketException e) {
                    return true;
                }
            }
        });
        Thread input = new Thread(FakePhone::commands);
        input.setDaemon(true);
        input.start();
        do {
            CountDownLatch done = new CountDownLatch(1);
            try {
                current = new InternetProxy(transport(socket), uplink, policy, fast, new InternetProxy.Listener() {
                    @Override public void onOnline() { say("online"); }
                    @Override public void onActive(boolean active) { say(active ? "active" : "quiet"); }
                    @Override public void onFast(boolean fast) { say(fast ? "fast" : "slow"); }
                    @Override public void onStats(String text) { say("stats: " + text); }
                    @Override public void onEnded(Throwable cause) {
                        say("ended: " + cause);
                        done.countDown();
                    }
                });
                current.start();
                done.await();
            } catch (IOException e) {
                if (!again) throw e;
            }
            if (again) Thread.sleep(200);
        } while (again);
    }

    static void commands() {
        try (BufferedReader r = new BufferedReader(new InputStreamReader(System.in))) {
            for (String line; (line = r.readLine()) != null; ) {
                String[] w = line.split(" ");
                InternetProxy p = current;
                switch (w[0]) {
                    case "saving": saving = w[1].equals("on"); break;
                    case "fast": fastOff = w[1].equals("off"); break;
                    case "offline": online = false; break;
                    case "online": online = true; break;
                    case "drop": p.stop(); break;
                    case "ping": p.ping(us -> say("ping " + us + " us")); break;
                    case "speed": p.speed(w[1].equals("to"), Integer.parseInt(w[2]), (b, ms) -> say("speed " + w[1] + " " + b + " " + ms)); break;
                }
            }
        } catch (IOException ignored) {
        }
    }
}
