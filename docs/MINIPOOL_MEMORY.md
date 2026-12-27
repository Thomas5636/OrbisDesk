# Extra 700 MB of RAM patch (experimental)

[English](MINIPOOL_MEMORY.md) | [Español](MINIPOOL_MEMORY-es.md)

An opt-in switch in Big Picture's settings, off by default, saved as `/data/orbisdesk/minipool.on`. It lets a game use memory the PS4 keeps for its mini-apps.

## Two parts, both needed

1. **Borrowing** ([patch-crema-minipool.py](../tools/vk-h0/patch-crema-minipool.py)): graphics use the mini-app pool (`/dev/dmem0`, 768 MB) first. Once the game's pool (`/dev/dmem1`, 4608 MB) has under 4096 MB free, which is soon after a game starts, GPU buffers of 1 MB or more come from the mini-app pool until it is full, then from the game's pool as before. A buffer the game's pool cannot fit is borrowed too. `reserve_mb=N` in the switch file changes the threshold.
2. **The limit** ([hw_dmem_budget.h](../native/hw_dmem_budget.h)): the kernel counts both pools together and stops their total at about 4607 MB. Buffers can be borrowed without the next part, but they only take the place of game-pool memory. In Root mode, the title writes 5376 MB to `kern.dmem.game_budget_limit`, the sysctl libkernel's `sceKernelSetGameDirectMemoryLimit` writes. It does so at each start and when the switch is turned on. The run log has one `PWDMEM budget` line per attempt.

The app's whole direct memory budget, 5248 MB, is then the ceiling: about 640 MB more than before, not the full 768 MB.

## Evidence

Measured with a diagnostic plugin inside a Unity game (Vulkan) on a base PS4, firmware 9.00, GoldHEN 2.4b18.3:

| Run | Extra memory obtained from `/dev/dmem0` at about 4607 MB |
| --- | --- |
| Limit not written | 0 MB |
| Limit written | 640 MB (budget read 5247 of 5248 MB) |

In a later game run the budget read 5248 of 5248 MB. These runs wrote the value from the game's process with the same system calls. The kernel has since accepted OrbisDesk's own write on the same console (`PWDMEM budget who=jailbreak raised limit_mb=5376 ... errno=0`, two runs). **It is not confirmed that this write alone lifts the limit:** the plugin may have raised it earlier in the same console session, so this still needs a run after a restart with the plugin's own raise off.

## Limits and risks

- Only a base PS4 that reports 4608 MB is written to. A PS4 Pro is left alone (`skipped` in the log): nothing was tested there.
- Only firmware 9.00 was tested.
- **Turning the switch off does not lower the limit.** The sysctl cannot be read, and writing 4608 MB back was refused (`EINVAL`). Whether it lasts until the console restarts is not known, so restart the console after turning the switch off.
- The memory belongs to the system's mini-apps. Close background apps and don't open one during a game.
- Memory readouts show 768 MB more in total, although about 640 MB can be used. Known bug: when part of the mini-app pool is already in use, counting its free memory fails (`PWMEM minipool counted ... free=-1`) and MangoHud's RAM figure leaves the pool out.
- A game that fills the new ceiling still runs out of memory.

## Console test

1. Turn the switch on in Big Picture's settings. The run log should show `PWDMEM budget who=switch raised limit_mb=5376`.
2. Restart OrbisDesk. It should show the same line with `who=jailbreak`.
3. Play a game that used to run out of memory. `radv/ps4: minipool:` lines report what is borrowed.
4. Turn the switch off, restart the console, and check that no `PWDMEM` line appears.

With the patch on, the on-screen RAM figure counts the borrowed memory too, so it can read above 4.5 GB.
