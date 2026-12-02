# Tarea 3 — Simulación de asignación de archivos (contigua, enlazada e indexada)

**Integrantes:** Gianfranco Caleni · Gabriel Guaiquipan

**Video de demostración:** https://youtu.be/Vi8uOmBHyg4

Simulador en C (C17) que administra un disco dividido en bloques y aplica uno de tres mecanismos de asignación. Crea archivos cada 2 s, y desde el segundo 30 elimina un archivo y simula un acceso lógico cada 5 s, registrando la fragmentación externa. Termina cuando un archivo nuevo no se puede almacenar y muestra estadísticas finales.

## 1. Compilación
Con las banderas exigidas por la rúbrica (compila sin warnings en Linux y macOS):
```bash
gcc -Wall -Wextra -std=c17 -o simulador simulador.c -lpthread
```
o simplemente `make`. Otros objetivos: `make test`, `make asan`, `make clean`.

## 2. Ejecución
**Modo interactivo** (pide los datos por teclado y valida cada uno):
```bash
./simulador
```
**Modo por argumentos:**
```bash
./simulador DISCO_MB BLOQUE_KB MECANISMO MIN_KB MAX_KB [opciones]
./simulador 10 4 contigua 50 150
./simulador 10 4 enlazada 50 150 --velocidad 10
./simulador 40 1 indexada 300 900 -v 10 -s 3
```
| Parámetro | Significado | Validación |
|---|---|---|
| `DISCO_MB` | tamaño del disco | entero, 1–1024 |
| `BLOQUE_KB` | tamaño de cada bloque | entero, 1–1024; el disco debe tener ≥ 8 bloques |
| `MECANISMO` | `contigua`, `enlazada` o `indexada` (también `1/2/3`, `c/e/i`) | uno de los tres |
| `MIN_KB`, `MAX_KB` | rango del tamaño aleatorio de los archivos | `1 ≤ MIN ≤ MAX ≤ tamaño del disco` |

Opciones (todas opcionales): `-v/--velocidad X` (1 = tiempo real, 10 = diez veces más rápido; los eventos mantienen su periodicidad en tiempo simulado), `-s/--semilla N` (reproduce una simulación), `-f/--filas N` (filas de la tabla de archivos; 0 = todas; por defecto 12), `-h/--ayuda`. **Ctrl+C** termina y muestra las estadísticas.

Cualquier valor inválido se rechaza con un mensaje: en modo interactivo se vuelve a preguntar; por argumentos el programa termina con código 2.

**Ejemplos de validación**

Por argumentos (el programa muestra el error y termina):
```
$ ./simulador 10 4 foo 50 150
error: mecanismo 'foo' invalido (use contigua, enlazada o indexada)

$ ./simulador 10 4 contigua 150 50
error: el tamano maximo (50 KB) no puede ser menor que el minimo (150 KB)
```

En modo interactivo (vuelve a preguntar hasta recibir un valor válido):
```
Mecanismo de asignacion (1 = contigua, 2 = enlazada, 3 = indexada, o su nombre): foo
  >> Opcion invalida: escriba contigua, enlazada, indexada (o 1, 2, 3).
Mecanismo de asignacion (1 = contigua, 2 = enlazada, 3 = indexada, o su nombre): contigua
Tamano MINIMO de los archivos (KB) [1 - 10240]: 150
Tamano MAXIMO de los archivos (KB) [150 - 10240]: 50
  >> Valor invalido: debe ser un numero entero entre 150 y 10240.
```

## 3. Cómo funciona
1. **Disco:** `nblocks = DISCO_MB·1024 / BLOQUE_KB` bloques. Cada bloque tiene: dueño (`owner`, −1 = libre), tipo (libre / datos / índice) y puntero `next` (usado por la enlazada). Cada archivo guarda además la lista ordenada de sus bloques, lo que permite el seguimiento y ubicación de todos los archivos en todo momento.
2. **Cada 2 s (t = 2, 4, 6…):** se crea `archivo_NNN` de tamaño aleatorio en `[MIN, MAX]` KB y se asigna según el mecanismo.
3. **Desde t = 30 s, cada 5 s (30, 35, 40…):** se **elimina** un archivo aleatorio (libera sus bloques) y se simula un **acceso** a una posición lógica (byte) de otro archivo aleatorio, mostrando bloque lógico, **bloque físico** y **accesos** necesarios. Luego se imprime la fragmentación externa, el mapa del disco y la tabla de archivos.
4. **Término:** si un archivo nuevo no se puede asignar, se detiene e imprime las estadísticas.

La salida es en vivo; el mapa usa `.` para libre y una letra/número por archivo (`@` = bloque índice). Si el disco tiene más de 512 bloques, cada carácter resume varios (`.` libre, `+` parcial, `#` lleno).

## 4. Los tres mecanismos
Un **acceso** = lectura de un bloque del disco. El directorio (inicio, primer bloque, primer índice) se asume en memoria y no se cuenta. Un puntero ocupa 4 bytes.

| | Contigua | Enlazada | Indexada |
|---|---|---|---|
| Bloques que ocupa un archivo | `⌈tamaño / B⌉` consecutivos | `⌈tamaño / (B−4)⌉` (4 B de puntero por bloque) | `d = ⌈tamaño / B⌉` de datos + `⌈d / (P−1)⌉` índices, con `P = B/4` |
| Política | primer ajuste (*first-fit*) | primeros bloques libres | primeros bloques libres |
| Overhead | ninguno | 4 B por bloque | bloques índice |
| Acceso al bloque lógico `k` | 1 (inicio + k) | **k + 1** (recorre la cadena leyendo punteros) | **⌊k/(P−1)⌋ + 2** (índices encadenados + bloque de datos) |
| Falla si | no hay hueco contiguo | no hay bloques libres suficientes | no hay bloques libres suficientes |

En la indexada cada bloque índice guarda `P−1` punteros a datos y 1 puntero al siguiente bloque índice (esquema enlazado de índices); un archivo pequeño usa un solo índice y cuesta 2 accesos.

En la enlazada, el acceso recorre de verdad la cadena next[] desde el primer bloque, sumando un acceso por cada bloque leído. En la indexada, el bloque físico se obtiene de la lista de bloques del archivo, y el costo se calcula sumando un acceso por cada bloque índice que hay que leer hasta llegar a la entrada k, más uno por el bloque de datos. En ambos casos, el resultado se contrasta con el seguimiento por archivo y, si no coincidiera, el programa aborta. Además, tras cada segundo simulado se verifica la consistencia global del disco.

## 5. Fragmentación externa
Se registra tras cada creación, eliminación y evento periódico:

`frag. externa (%) = (bloques libres − hueco libre más grande) / bloques libres × 100`

(0 % = todo el espacio libre está junto; alto = el espacio libre está disperso en huecos pequeños). Se informan también cantidad de huecos y hueco mayor. En contigua puede **impedir** una asignación (la simulación termina con ese motivo, indicando que había espacio total suficiente); en enlazada e indexada cualquier bloque libre sirve, así que solo se registra. El registro completo queda en `fragmentacion.csv` (t, libres, huecos, hueco mayor, fragmentación, utilización).

## 6. Estadísticas finales
Motivo de término (sin espacio / fragmentación externa), tiempo simulado, utilización (bloques ocupados, de datos, overhead de punteros o índices, máxima y promedio), archivos creados/eliminados/activos, fragmentación externa (final, máxima, promedio), fragmentación interna y promedio y máximo de accesos para localizar bloques.

## 7. Decisiones de diseño y supuestos
- Los tamaños de archivo se definen en **KB** (enteros) y se eligen con distribución uniforme.
- Los eventos de t = 30, 35, … ocurren después de la creación del mismo segundo, en el orden: eliminar → acceder.
- Un archivo que no cabe termina la simulación aun cuando uno más pequeño sí cabría (según el enunciado).
- La simulación avanza por segundos simulados en un solo hilo; el factor de velocidad solo escala la espera real, no el modelo.
- Se usa primer ajuste para contigua por simplicidad y porque es el criterio más habitual.

## 8. Parámetros sugeridos para probar
| Objetivo | Comando |
|---|---|
| Ver el mapa bloque a bloque (≤ 512 bloques) | `./simulador 1 4 contigua 5 60 -v 10 -s 2` (también `enlazada`, `indexada`) |
| Contigua terminando por fragmentación externa | `./simulador 10 4 contigua 50 150 -v 20 -s 1` |
| Costo de acceso enlazada vs indexada (cadenas largas, varios índices) | `./simulador 40 1 enlazada 300 900 -v 10 -s 3` y `... indexada ...` |
| Tiempo real (un archivo cada 2 s) | `./simulador 1 4 contigua 5 60` |

## 9. Ejemplos de ejecución de las tres asignaciones
Los tres ejemplos usan el mismo disco (1 MB, bloques de 4 KB = 256 bloques), el mismo rango de archivos (5–60 KB) y la misma semilla, así que se crean los mismos archivos y se pueden comparar. Son extractos de la salida real.

### 9.1 Contigua
```bash
./simulador 1 4 contigua 5 60 -v 5 -s 2
```
```
[t=  30 s] CREAR   archivo_015 (32 KB) -> 8 bloques | bloques [129-136] | libres=119 (46.5%) | frag.ext=0.0%
[t=  30 s] ELIMINAR archivo_007 (19 KB, 5 bloques) -> libera bloques [59-63]
[t=  30 s] ACCESO  archivo_008 posicion logica 5076 (byte) -> bloque logico 1 -> BLOQUE FISICO 65 | accesos a disco: 1
...
[t=  40 s] ACCESO  archivo_017 posicion logica 34605 (byte) -> bloque logico 8 -> BLOQUE FISICO 145 | accesos a disco: 1
  Fragmentacion externa: 24.8%  (bloques libres=105, huecos=4, hueco mayor=79 bloques)
  Mapa del disco (1 caracter = 1 bloque; '.' libre, letra/numero = archivo):
        0 |AAAAAAAAAAAAASSS.........CCCDDDDDDDDDDDEEEEEEFFFFFFFFFFFFFFPP...|
       64 |HHHHHHIIIIIIIJJJJJJJJJJJKKKKKKKLLLLL..............NNNNNNNNNNNNNN|
      128 |NOOOOOOOOQQQQQQQQQQQRRRRRRRRRRRRRRRTTTTTTTTTTTTTT...............|
      192 |................................................................|
...
[t=  72 s] CREAR   archivo_036 (57 KB) necesita 15 bloques -> NO SE PUDO ASIGNAR
*** FIN DE LA SIMULACION: la fragmentacion externa impide la asignacion contigua: archivo_036 necesita 15
    bloques consecutivos, hay 31 bloques libres pero el hueco mayor es de 11 bloques (7 huecos) ***
```
Cada archivo ocupa bloques consecutivos y cualquier acceso cuesta 1 lectura. La simulación termina por **fragmentación externa**: hay 31 bloques libres, pero ningún hueco de 15. Resultado: 35 archivos creados, 9 eliminados, promedio de accesos 1,00.

### 9.2 Enlazada
```bash
./simulador 1 4 enlazada 5 60 -v 5 -s 2
```
```
[t=  30 s] CREAR   archivo_015 (32 KB) -> 9 bloques (con puntero de 4 B en cada uno) | cadena: 134-142 | libres=113 (44.1%) | frag.ext=0.0%
[t=  30 s] ELIMINAR archivo_007 (19 KB, 5 bloques) -> libera cadena: 61-65
[t=  30 s] ACCESO  archivo_008 posicion logica 5076 (byte) -> bloque logico 1 -> BLOQUE FISICO 67 | accesos a disco: 2
[t=  35 s] ACCESO  archivo_008 posicion logica 18609 (byte) -> bloque logico 4 -> BLOQUE FISICO 70 | accesos a disco: 5
[t=  40 s] ACCESO  archivo_017 posicion logica 34605 (byte) -> bloque logico 8 -> BLOQUE FISICO 148 | accesos a disco: 9
...
*** FIN DE LA SIMULACION: espacio insuficiente: archivo_039 necesita 11 bloques y solo hay 0 libres ***
```
Por los 4 B de puntero, un archivo de 32 KB necesita 9 bloques en vez de 8. El acceso al bloque lógico *k* cuesta *k* + 1 lecturas, porque se recorre la cadena. Como sirve cualquier bloque libre, la simulación termina por **espacio insuficiente**. Resultado: 38 archivos creados, 10 eliminados, promedio de accesos 5,10 (máximo 10).

### 9.3 Indexada
```bash
./simulador 1 4 indexada 5 60 -v 5 -s 2
```
```
[t=  30 s] CREAR   archivo_015 (32 KB) -> 9 bloques (datos + indice) | indice=[143] datos=[144-151] | libres=104 (40.6%) | frag.ext=0.0%
[t=  30 s] ELIMINAR archivo_007 (19 KB, 6 bloques) -> libera indice=[65] datos=[66-70]
[t=  30 s] ACCESO  archivo_008 posicion logica 5076 (byte) -> bloque logico 1 -> BLOQUE FISICO 73 | accesos a disco: 2
[t=  40 s] ACCESO  archivo_017 posicion logica 34605 (byte) -> bloque logico 8 -> BLOQUE FISICO 158 | accesos a disco: 2
...
*** FIN DE LA SIMULACION: espacio insuficiente: archivo_034 necesita 15 bloques y solo hay 11 libres ***
```
Cada archivo usa sus bloques de datos más un bloque índice (`@` en el mapa), y el acceso cuesta 2 lecturas (índice + datos) sin importar la posición. Resultado: 33 archivos creados, 8 eliminados, promedio de accesos 2,00.

### 9.4 Comparación
| | Contigua | Enlazada | Indexada |
|---|---|---|---|
| Motivo de término | fragmentación externa | espacio insuficiente | espacio insuficiente |
| Archivos creados / eliminados | 35 / 9 | 38 / 10 | 33 / 8 |
| Promedio de accesos | 1,00 | 5,10 | 2,00 |

## 10. Pruebas realizadas
Compilación sin warnings (`-Wall -Wextra -std=c17`, también con `-pedantic`); 60 simulaciones con distintos discos, bloques y semillas bajo AddressSanitizer + UBSan + LeakSanitizer sin errores; verificación de tiempo real (un archivo cada 2 s) y de Ctrl+C; validación de entradas inválidas en ambos modos.

## 11. Estructura
```
simulador.c   código fuente completo (un solo archivo, comentado por secciones)
Makefile      compilación y objetivos de prueba
README.md     este documento
.gitignore
```
