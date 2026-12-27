# Parche de 700 MB de RAM extra (experimental)

[English](MINIPOOL_MEMORY.md) | [Español](MINIPOOL_MEMORY-es.md)

Un interruptor opcional en los ajustes de Big Picture, desactivado por defecto, guardado como `/data/orbisdesk/minipool.on`. Permite que un juego use memoria que la PS4 reserva para sus mini-apps.

## Dos partes, ambas necesarias

1. **El préstamo** ([patch-crema-minipool.py](../tools/vk-h0/patch-crema-minipool.py)): los gráficos usan primero el pool de mini-apps (`/dev/dmem0`, 768 MB). En cuanto al pool del juego (`/dev/dmem1`, 4608 MB) le quedan menos de 4096 MB libres, poco después de arrancar un juego, los búferes de GPU de 1 MB o más salen del pool de mini-apps hasta que se llena, y después del pool del juego como antes. También se toma prestado un búfer que no cabe en el pool del juego. `reserve_mb=N` en el archivo del interruptor cambia el umbral.
2. **El límite** ([hw_dmem_budget.h](../native/hw_dmem_budget.h)): el kernel cuenta los dos pools juntos y detiene su total en unos 4607 MB. Se pueden tomar búferes prestados sin la parte siguiente, pero solo ocupan el lugar de memoria del pool del juego. En modo Root, el título escribe 5376 MB en `kern.dmem.game_budget_limit`, el sysctl que escribe `sceKernelSetGameDirectMemoryLimit` de libkernel. Lo hace en cada arranque y al activar el interruptor. El registro de la ejecución tiene una línea `PWDMEM budget` por intento.

El techo pasa a ser todo el presupuesto de memoria directa de la aplicación, 5248 MB: unos 640 MB más que antes, no los 768 MB completos.

## Evidencia

Medido con un plugin de diagnóstico dentro de un juego de Unity (Vulkan) en una PS4 base, firmware 9.00, GoldHEN 2.4b18.3:

| Ejecución | Memoria extra obtenida de `/dev/dmem0` a unos 4607 MB |
| --- | --- |
| Límite sin escribir | 0 MB |
| Límite escrito | 640 MB (el presupuesto marcaba 5247 de 5248 MB) |

En una ejecución posterior del juego el presupuesto marcaba 5248 de 5248 MB. Estas ejecuciones escribieron el valor desde el proceso del juego con las mismas llamadas al sistema. El kernel ha aceptado después la escritura del propio OrbisDesk en la misma consola (`PWDMEM budget who=jailbreak raised limit_mb=5376 ... errno=0`, dos ejecuciones). **No está confirmado que esa escritura por sí sola suba el límite:** el plugin pudo haberlo subido antes en la misma sesión de la consola, así que falta una ejecución tras reiniciar y con la subida del plugin desactivada.

## Límites y riesgos

- Solo se escribe en una PS4 base que informe de 4608 MB. Una PS4 Pro no se toca (`skipped` en el registro): allí no se probó nada.
- Solo se probó el firmware 9.00.
- **Desactivar el interruptor no baja el límite.** El sysctl no se puede leer, y volver a escribir 4608 MB fue rechazado (`EINVAL`). No se sabe si dura hasta que se reinicia la consola, así que reinicia la consola después de desactivar el interruptor.
- La memoria pertenece a las mini-apps del sistema. Cierra las aplicaciones en segundo plano y no abras ninguna durante un juego.
- Las lecturas de memoria muestran 768 MB más en total, aunque se pueden usar unos 640 MB. Fallo conocido: cuando parte del pool de mini-apps ya está en uso, el recuento de su memoria libre falla (`PWMEM minipool counted ... free=-1`) y la cifra de RAM de MangoHud deja fuera el pool.
- Un juego que llene el nuevo techo se sigue quedando sin memoria.

## Prueba en consola

1. Activa el interruptor en los ajustes de Big Picture. El registro debe mostrar `PWDMEM budget who=switch raised limit_mb=5376`.
2. Reinicia OrbisDesk. Debe mostrar la misma línea con `who=jailbreak`.
3. Juega a un juego que antes se quedaba sin memoria. Las líneas `radv/ps4: minipool:` indican cuánto se ha tomado prestado.
4. Desactiva el interruptor, reinicia la consola y comprueba que no aparece ninguna línea `PWDMEM`.

Con el parche activado, la cifra de RAM en pantalla cuenta también la memoria prestada, así que puede pasar de 4,5 GB.
