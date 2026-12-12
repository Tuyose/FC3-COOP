// Live Frida probe for the user's Far Cry 3 Patch 1.05 Lua helpers.
// Usage: frida -p <farcry3-pid> -l tools/frida/trace_fc3_105_lua.js
// This is read-only: it observes calls and never installs a game hook.

'use strict';

const mod = Process.findModuleByName('FC3.dll') || Process.findModuleByName('FC3_d3d11.dll');
if (!mod) {
    console.log('[!] FC3 engine module is not loaded.');
} else {
    const isDx11 = mod.name === 'FC3_d3d11.dll';
    const rvas = isDx11
        ? {
              lua_pushnumber: 0x00273397,
              lua_pushstring: 0x00273415,
          }
        : {
              ctimer_update: 0x00258A2D,
              lua_pushnumber: 0x00272A34,
              lua_pushstring: 0x00272AB2,
              getS: 0x002765FD,
              lua_load: 0x00273148,
              luaD_protectedparser: 0x0028A256,
              luaD_pcall: 0x0028A1C8,
              f_call: 0x00289D03,
          };

    console.log(`[+] ${mod.name} @ ${mod.base} (size 0x${mod.size.toString(16)})`);

    const counts = {};
    for (const [name, rva] of Object.entries(rvas)) {
        const target = mod.base.add(rva);
        counts[name] = 0;
        try {
            Interceptor.attach(target, {
                onEnter(args) {
                    counts[name] += 1;
                    if (counts[name] <= 20) {
                        console.log(`[${name}] #${counts[name]} L=${args[0]} arg1=${args[1]}`);
                    }
                },
            });
            console.log(`[+] ${name} RVA 0x${rva.toString(16)} @ ${target}`);
        } catch (error) {
            console.log(`[!] ${name} hook failed: ${error}`);
        }
    }

    setInterval(() => console.log(`[summary] ${JSON.stringify(counts)}`), 5000);
}
