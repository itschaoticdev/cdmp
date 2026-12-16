# CDMP plugins (API 1, CDMP 0.5.114 and newer)

Another `.asi` mod can use the CDMP co-op link: know whether a co-op session is up and who the other player is,
send its own data to the other player's copy of the same plugin, and hear about session and world changes.

- Header: [`include/cdmp_plugin.h`](../include/cdmp_plugin.h) (plain C, no CDMP code to link).
- Example: [`examples/hello_plugin`](../examples/hello_plugin/hello_plugin.cpp) (CMake target `cdmp_example_plugin`,
  builds `cdmp_hello_plugin.asi`).

## Finding CDMP

The functions are exported by `cdmp.asi` and looked up at run time with `GetModuleHandleW(L"cdmp.asi")` +
`GetProcAddress`; `cdmp_load(&api)` in the header does it for you and returns 0 when CDMP is not loaded (or is
older than API 1), so your mod also works without CDMP. ASI loaders load mods in name order: call `cdmp_load`
from your own thread or a later point (the example retries for a minute), not from `DllMain`.

```c
#include "cdmp_plugin.h"
static cdmp_api g_cdmp;

static void on_message(const char* channel, const unsigned char* data, unsigned int len, void* user) { ... }
static void on_event(int event, void* user) { if (event == CDMP_EVENT_CONNECTED) { ... } }

if (cdmp_load(&g_cdmp) && g_cdmp.api_version() >= 1) {
    g_cdmp.register_channel("mymod.sync", on_message, NULL);
    g_cdmp.add_event_listener(on_event, NULL);
}
...
int r = g_cdmp.send("mymod.sync", data, len);   /* CDMP_OK or a CDMP_ERR_* code */
```

## Functions

| Export | What it does |
|---|---|
| `int cdmp_api_version(void)` | `CDMP_PLUGIN_API_VERSION` of the running CDMP (1). |
| `const char* cdmp_mod_version(void)` | `"0.5.114"`. |
| `int cdmp_is_connected(void)` | 1 while a co-op session with the other player is up. |
| `int cdmp_is_host(void)` | 1 when we host that session. |
| `int cdmp_in_world(void)` | 1 while our own player is in the world (not loading, not in the menu). |
| `int cdmp_peer_name(char* buf, int size)` | The other player's name (UTF-8, NUL ended); returns its length, 0 when not connected. |
| `int cdmp_register_channel(name, fn, user)` | Receive messages sent on `name` by the other player's plugin. One plugin per name. |
| `int cdmp_unregister_channel(name)` | Stop receiving. |
| `int cdmp_send(channel, data, len)` | Send to the other player's plugin on that channel. The channel must be registered here too. |
| `int cdmp_add_event_listener(fn, user)` / `cdmp_remove_event_listener(fn, user)` | Session and world events. |

Events: `CDMP_EVENT_CONNECTED`, `CDMP_EVENT_DISCONNECTED`, `CDMP_EVENT_PEER_CHANGED` (someone else is on the
other side now), `CDMP_EVENT_WORLD_ENTERED`, `CDMP_EVENT_WORLD_LEFT`. CDMP co-op is two players, so "a peer
joined / left" is CONNECTED / DISCONNECTED.

## Threads

Every callback runs on **CDMP's network thread**, one at a time, never on the game's thread. Keep callbacks short:
no waiting, no game calls that need the game thread; copy the data and hand it to your own code. Every exported
function can be called from any thread, also from inside a callback.

## Safety

A crash inside a callback (access violation, C++ exception...) is caught: that channel or listener is switched off,
`cdmp.log` gets a `Plugins:` line, and the game and co-op keep running. Unregister before your DLL unloads.

## Limits

- Channel names: 1-32 of `A-Z a-z 0-9 . _ -`; use `"yourmod.something"`. 64 channels and 64 listeners in all.
- A message carries at most 16 KB (`CDMP_ERR_TOO_BIG`).
- At most 30 messages a second per channel and 64 KB a second for all plugins together (`CDMP_ERR_RATE`); up to
  256 messages wait while the link is busy (`CDMP_ERR_FULL`). Plugin messages only take the co-op link's spare room,
  so the game's own traffic always goes first.
- Messages arrive reliably and once. Send a sequence number if their order matters to you.
- A message on a channel the other side has not registered (they don't run your plugin) is dropped there quietly
  (one `Plugins:` line in their log). Nothing is sent while not connected (`CDMP_ERR_NOT_CONNECTED`).
- CDMP 0.5.113 and older drop plugin messages (they don't know them); `cdmp_load` fails on them.

## Mods in co-op (0.5.114)

Separately from plugins, when two players connect each side sends the list of its other mods (every other `.asi`
and the proxy DLLs next to the game exe: ReShade/RenoDX `dxgi.dll`, ASI loaders `dinput8.dll` / `version.dll`...,
each with its size and a hash of the file). The two are compared, `cdmp.log` gets a `Mods: compared with ...` line,
and if they differ one notice names them on screen ("Mods differ from X: you have A (they don't); they have B (you
don't); other version: C"). A mod only one of you runs is the usual reason the two games behave differently.
