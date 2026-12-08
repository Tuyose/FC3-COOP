// Live Frida tracer for Far Cry 3 (Patch 1.06 DX9 / DX11)
// Usage: frida -n farcry3_d3d11.exe -l tools/frida/trace_domino_boxes.js
// Logs engine module base, mpdlc1_aegir/fc3_main string state, and Lua/Domino strings passed to native APIs.

'use strict';

function findEngineModule() {
    return Process.findModuleByName('FC3_d3d11.dll') || Process.findModuleByName('FC3.dll');
}

const mod = findEngineModule();
if (!mod) {
    console.log('[!] Neither FC3_d3d11.dll nor FC3.dll is loaded yet.');
} else {
    console.log(`[+] Engine: ${mod.name} @ ${mod.base} (size 0x${mod.size.toString(16)})`);

    // Verify whether in-memory mpdlc1_aegir -> fc3_main redirect is active
    const aegirMatches = Memory.scanSync(mod.base, mod.size, '6d 70 64 6c 63 31 5f 61 65 67 69 72');
    console.log(`[+] Live occurrences of 'mpdlc1_aegir': ${aegirMatches.length}`);
    for (const m of aegirMatches) {
        console.log(`    -> ${m.address} (RVA 0x${m.address.sub(mod.base).toString(16)})`);
    }

    // Trace Winsock UDP traffic on storm::echo / CoopSync ports for loopback diagnostics
    const ws2 = Process.findModuleByName('ws2_32.dll');
    if (ws2) {
        const sendtoAddr = ws2.findExportByName('sendto');
        if (sendtoAddr) {
            let count = 0;
            Interceptor.attach(sendtoAddr, {
                onEnter(args) {
                    if (count < 25) {
                        const len = args[2].toInt32();
                        const sa = args[4];
                        if (!sa.isNull()) {
                            const portBE = sa.add(2).readU16();
                            const port = ((portBE & 0xff) << 8) | ((portBE >> 8) & 0xff);
                            if (port >= 9000 && port <= 9020) {
                                count++;
                                console.log(`[UDP sendto] port=${port} len=${len}`);
                            }
                        }
                    }
                }
            });
        }
    }
}
