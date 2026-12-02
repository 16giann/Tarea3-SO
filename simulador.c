/*
 * simulador.c - Simulacion de asignacion de archivos en disco
 *               (contigua, enlazada e indexada)
 *
 * Tarea 3, Sistemas Operativos.
 *
 * Compilacion (banderas de la rubrica):
 *     gcc -Wall -Wextra -std=c17 -o simulador simulador.c -lpthread
 *
 * Uso:
 *     ./simulador modo interactivo (pide los datos por teclado)
 *     ./simulador DISCO_MB BLOQUE_KB MECANISMO MIN_KB MAX_KB [opciones]
 *         MECANISMO = contigua | enlazada | indexada
 *     opciones:  -v, --velocidad X   factor de velocidad (1 = tiempo real, 10 = 10 veces mas rapido)
 *                -s, --semilla N     semilla aleatoria (reproducibilidad)
 *                -f, --filas N       filas de la tabla de archivos (0 = todas), por defecto 12
 *                -h, --ayuda
 *
 * MODELO DE LA SIMULACION
 *   - El disco se divide en bloques; se lleva el registro de cada bloque (libre u ocupado,
 *     a que archivo pertenece y si es de datos o de indice).
 *   - Cada 2 s se crea un archivo de tamano aleatorio dentro del rango dado.
 *   - Desde el segundo 30, cada 5 s: se elimina un archivo al azar y se simula el acceso a una
 *     posicion logica de otro archivo al azar (se muestra el bloque fisico y los accesos).
 *   - La simulacion termina cuando un archivo nuevo no cabe (sin espacio, o fragmentacion
 *     externa en asignacion contigua). Se imprimen las estadisticas finales.
 *   - "Acceso" = lectura de un bloque del disco. El directorio (inicio/longitud, primer bloque,
 *     primer bloque indice) se supone en memoria y no se cuenta.
 *   - Un puntero ocupa PTR_SIZE = 4 bytes.
 */

#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/*  Constantes    */

#define PTR_SIZE        4      /* bytes por puntero    */
#define CREATE_PERIOD   2    /* se crea un archivo cada 2 s     */
#define PERIODIC_START  30     /* desde el segundo 30 empiezan eliminar + acceso */
#define PERIODIC_PERIOD 5     /* ... y se repiten cada 5 s     */
#define MAX_DISK_MB     1024
#define MAX_BLOCK_KB    1024
#define MIN_BLOCKS      8

typedef enum { M_CONTIGUA = 1, M_ENLAZADA = 2, M_INDEXADA = 3 } Mech;
typedef enum { AL_OK, AL_NOSPACE, AL_FRAG } AllocResult;
enum { K_FREE = 0, K_DATA = 1, K_INDEX = 2 };

static const char *MECH_NAME[] = { "", "contigua", "enlazada", "indexada" };

/*  Estructuras   */

typedef struct {
    long disk_mb, block_kb, min_kb, max_kb;
    Mech mech;
    double speed;
    uint64_t seed;
    int rows;
    long block_bytes;      /* bytes por bloque   */
    int nblocks;           /* cantidad de bloques del disco    */
    long ptrs_per_block;   /* punteros que caben en un bloque indice  */
} Params;

typedef struct {
    int id;
    char name[24];
    long size_bytes;
    bool active;
    int n_data;            /* bloques de datos   */
    int *data;             /* bloques de datos en orden logico (seguimiento)  */
    int n_idx;             /* bloques indice (solo indexada)  */
    int *idx;
    int first;             /* contigua: bloque inicial; enlazada: primer bloque */
    int t_created;
} File;

typedef struct {
    int t, free_blocks, holes, largest;
    double frag, util;
} Sample;

typedef struct {
    Params p;
    /* tabla de bloques del disco */
    int *owner;            /* id del archivo dueno del bloque, -1 = libre  */
    int *next;             /* enlazada: puntero al bloque siguiente (-1 = fin) */
    unsigned char *kind;   /* K_FREE / K_DATA / K_INDEX      */
    int free_blocks;
    /* archivos */
    File *files;
    int nfiles, capfiles, active;
    long created, deleted;
    /* estadisticas de acceso */
    long lookups, acc_total, acc_max;
    /* registro de fragmentacion */
    Sample *hist;
    int nhist, caphist;
    double frag_sum, frag_max, util_sum, util_max;
    long samples;
    uint64_t rng;
    int t;
    char end_reason[256];
} Sim;

static volatile sig_atomic_t g_stop = 0;
static void on_sigint(int sig) { (void)sig; g_stop = 1; }

/*  Utilidades   */

static void die(const char *msg) {
    fprintf(stderr, "error fatal: %s\n", msg);
    exit(2);
}

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) die("sin memoria");
    return p;
}

static uint64_t rnd_next(Sim *s) {    /* splitmix64 */
    uint64_t z = (s->rng += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static long rnd_range(Sim *s, long lo, long hi) {   /* entero uniforme en [lo, hi] */
    if (hi <= lo) return lo;
    return lo + (long)(rnd_next(s) % (uint64_t)(hi - lo + 1));
}

static long ceil_div(long a, long b) { return (a + b - 1) / b; }

static char file_symbol(int id) {
    static const char *sym = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    return sym[(id - 1) % 62];
}

/* Formatea una lista de bloques comprimiendo secuencias consecutivas: "5-9,12,20-23" */
static void fmt_blocks(const int *a, int n, char *buf, size_t cap) {
    size_t o = 0;
    int ranges = 0;
    buf[0] = 0;
    for (int i = 0; i < n;) {
        int j = i;
        while (j + 1 < n && a[j + 1] == a[j] + 1) j++;
        if (ranges == 8) {
            snprintf(buf + o, cap - o, ",...(+%d bloques)", n - i);
            return;
        }
        int w;
        if (j == i) w = snprintf(buf + o, cap - o, "%s%d", ranges ? "," : "", a[i]);
        else        w = snprintf(buf + o, cap - o, "%s%d-%d", ranges ? "," : "", a[i], a[j]);
        if (w < 0 || (size_t)w >= cap - o) return;
        o += (size_t)w;
        ranges++;
        i = j + 1;
    }
}

/*  Disco: bloques libres/ocupados y fragmentacion   */

static void scan_holes(const Sim *s, int *holes, int *largest) {
    int run = 0;
    *holes = 0; *largest = 0;
    for (int i = 0; i < s->p.nblocks; i++) {
        if (s->owner[i] < 0) {
            run++;
            if (run == 1) (*holes)++;
            if (run > *largest) *largest = run;
        } else run = 0;
    }
}

/* Fragmentacion externa = porcentaje del espacio libre que NO esta en el hueco mayor. */
static double frag_percent(int free_blocks, int largest) {
    if (free_blocks <= 0) return 0.0;
    return 100.0 * (double)(free_blocks - largest) / (double)free_blocks;
}

static double util_percent(const Sim *s) {
    return 100.0 * (double)(s->p.nblocks - s->free_blocks) / (double)s->p.nblocks;
}

/* Guarda una muestra en el registro de fragmentacion externa. */
static Sample record_sample(Sim *s) {
    Sample m;
    int holes, largest;
    scan_holes(s, &holes, &largest);
    m.t = s->t; m.free_blocks = s->free_blocks; m.holes = holes; m.largest = largest;
    m.frag = frag_percent(s->free_blocks, largest);
    m.util = util_percent(s);
    if (s->nhist == s->caphist) {
        s->caphist = s->caphist ? s->caphist * 2 : 256;
        s->hist = realloc(s->hist, (size_t)s->caphist * sizeof *s->hist);
        if (!s->hist) die("sin memoria");
    }
    s->hist[s->nhist++] = m;
    s->frag_sum += m.frag; s->util_sum += m.util; s->samples++;
    if (m.frag > s->frag_max) s->frag_max = m.frag;
    if (m.util > s->util_max) s->util_max = m.util;
    return m;
}

static void mark_blocks(Sim *s, int id, const int *b, int n, unsigned char kind) {
    for (int i = 0; i < n; i++) { s->owner[b[i]] = id; s->kind[b[i]] = kind; }
    s->free_blocks -= n;
}

static void take_free(const Sim *s, int count, int *out) {   /* primeros 'count' bloques libres */
    int n = 0;
    for (int i = 0; i < s->p.nblocks && n < count; i++)
        if (s->owner[i] < 0) out[n++] = i;
}

/*  Asignacion (tres mecanismos)    */

/* Bloques de datos que necesita un archivo y bloques totales (incluyendo indices). */
static void blocks_needed(const Sim *s, long size, int *n_data, int *n_idx) {
    long B = s->p.block_bytes;
    switch (s->p.mech) {
    case M_ENLAZADA:                              /* cada bloque pierde PTR_SIZE bytes en el puntero */
        *n_data = (int)ceil_div(size, B - PTR_SIZE); *n_idx = 0; break;
    case M_INDEXADA: {                            /* cada bloque indice: (P-1) entradas + 1 puntero al siguiente indice */
        long per = s->p.ptrs_per_block - 1;
        *n_data = (int)ceil_div(size, B);
        *n_idx = (int)ceil_div(*n_data, per);
        break; }
    default:
        *n_data = (int)ceil_div(size, B); *n_idx = 0; break;
    }
}

/* Contigua: primer ajuste (first-fit). */
static AllocResult alloc_contiguous(Sim *s, File *f, int need) {
    if (s->free_blocks < need) return AL_NOSPACE;
    int start = -1, run = 0, cand = 0;
    for (int i = 0; i < s->p.nblocks; i++) {
        if (s->owner[i] < 0) {
            if (run == 0) cand = i;
            if (++run == need) { start = cand; break; }
        } else run = 0;
    }
    if (start < 0) return AL_FRAG;   /* hay espacio total pero no un hueco contiguo */
    f->data = xmalloc((size_t)need * sizeof(int));
    for (int i = 0; i < need; i++) f->data[i] = start + i;
    f->n_data = need; f->first = start;
    mark_blocks(s, f->id, f->data, need, K_DATA);
    return AL_OK;
}

/* Enlazada: cualquier bloque libre sirve; se encadenan con punteros dentro de los bloques. */
static AllocResult alloc_linked(Sim *s, File *f, int need) {
    if (s->free_blocks < need) return AL_NOSPACE;
    f->data = xmalloc((size_t)need * sizeof(int));
    take_free(s, need, f->data);
    f->n_data = need; f->first = f->data[0];
    mark_blocks(s, f->id, f->data, need, K_DATA);
    for (int i = 0; i < need; i++) s->next[f->data[i]] = (i + 1 < need) ? f->data[i + 1] : -1;
    return AL_OK;
}

/* Indexada: bloque(s) indice + bloques de datos; indices encadenados si no caben las entradas. */
static AllocResult alloc_indexed(Sim *s, File *f, int n_data, int n_idx) {
    int total = n_data + n_idx;
    if (s->free_blocks < total) return AL_NOSPACE;
    int *tmp = xmalloc((size_t)total * sizeof(int));
    take_free(s, total, tmp);
    f->idx = xmalloc((size_t)n_idx * sizeof(int));
    f->data = xmalloc((size_t)n_data * sizeof(int));
    memcpy(f->idx, tmp, (size_t)n_idx * sizeof(int));
    memcpy(f->data, tmp + n_idx, (size_t)n_data * sizeof(int));
    free(tmp);
    f->n_idx = n_idx; f->n_data = n_data; f->first = f->idx[0];
    mark_blocks(s, f->id, f->idx, n_idx, K_INDEX);
    mark_blocks(s, f->id, f->data, n_data, K_DATA);
    return AL_OK;
}

static void free_file_blocks(Sim *s, File *f) {
    for (int i = 0; i < f->n_data; i++) { int b = f->data[i]; s->owner[b] = -1; s->kind[b] = K_FREE; s->next[b] = -1; }
    for (int i = 0; i < f->n_idx; i++)  { int b = f->idx[i];  s->owner[b] = -1; s->kind[b] = K_FREE; s->next[b] = -1; }
    s->free_blocks += f->n_data + f->n_idx;
    free(f->data); free(f->idx);
    f->data = NULL; f->idx = NULL;
}

/*  Localizacion de un bloque (acceso logico -> fisico) y su costo   */

/* Devuelve la cantidad de accesos (lecturas de bloque) y el bloque fisico en *phys. */
static int locate(const Sim *s, const File *f, long pos, long *logical, int *phys) {
    long B = s->p.block_bytes;
    int acc = 0;
    switch (s->p.mech) {
    case M_CONTIGUA: {
        long k = pos / B;
        *logical = k;
        *phys = f->first + (int)k;   /* calculo directo: inicio + desplazamiento */
        acc = 1;
        break; }
    case M_ENLAZADA: {
        long k = pos / (B - PTR_SIZE);
        *logical = k;
        int cur = f->first;
        acc = 1;       /* lee el primer bloque */
        for (long i = 0; i < k; i++) {   /* recorre la cadena leyendo el puntero de cada bloque */
            cur = s->next[cur];
            acc++;
        }
        *phys = cur;
        break; }
    default: { /* indexada */
        long per = s->p.ptrs_per_block - 1;
        long k = pos / B;
        *logical = k;
        long j = k / per, off = k % per;
        for (long i = 0; i <= j; i++) acc++;  /* lee el bloque indice 0..j (encadenados) */
        *phys = f->data[j * per + off];   /* entrada 'off' del bloque indice j */
        acc++;     /* lee el bloque de datos */
        break; }
    }
    return acc;
}

/*  Verificacion interna de consistencia    */

static void verify(const Sim *s) {
    int free_count = 0;
    for (int i = 0; i < s->p.nblocks; i++) if (s->owner[i] < 0) free_count++;
    if (free_count != s->free_blocks) die("inconsistencia: contador de bloques libres");
    long used = 0;
    for (int i = 0; i < s->nfiles; i++) {
        const File *f = &s->files[i];
        if (!f->active) continue;
        for (int k = 0; k < f->n_data; k++)
            if (s->owner[f->data[k]] != f->id || s->kind[f->data[k]] != K_DATA) die("inconsistencia: bloque de datos");
        for (int k = 0; k < f->n_idx; k++)
            if (s->owner[f->idx[k]] != f->id || s->kind[f->idx[k]] != K_INDEX) die("inconsistencia: bloque indice");
        if (s->p.mech == M_ENLAZADA) {              /* la cadena en disco debe coincidir con lo registrado */
            int cur = f->first, n = 0;
            while (cur >= 0 && n <= f->n_data) { if (n < f->n_data && f->data[n] != cur) die("inconsistencia: cadena"); cur = s->next[cur]; n++; }
            if (n != f->n_data) die("inconsistencia: largo de cadena");
        }
        used += f->n_data + f->n_idx;
    }
    if (used != s->p.nblocks - s->free_blocks) die("inconsistencia: bloques usados");
}

/*  Salida por pantalla   */

static void describe_location(const Sim *s, const File *f, char *buf, size_t cap) {
    char a[200], b[200];
    switch (s->p.mech) {
    case M_CONTIGUA:
        snprintf(buf, cap, "bloques [%d-%d]", f->first, f->first + f->n_data - 1);
        break;
    case M_ENLAZADA:
        fmt_blocks(f->data, f->n_data, a, sizeof a);
        snprintf(buf, cap, "cadena: %s", a);
        break;
    default:
        fmt_blocks(f->idx, f->n_idx, a, sizeof a);
        fmt_blocks(f->data, f->n_data, b, sizeof b);
        snprintf(buf, cap, "indice=[%s] datos=[%s]", a, b);
        break;
    }
}

static void print_map(const Sim *s) {
    int N = s->p.nblocks;
    int cells = N <= 512 ? N : 512;
    int group = (N + cells - 1) / cells;
    cells = (N + group - 1) / group;
    if (group == 1)
        printf("  Mapa del disco (1 caracter = 1 bloque; '.' libre, letra/numero = archivo%s):\n",
               s->p.mech == M_INDEXADA ? ", '@' = bloque indice" : "");
    else
        printf("  Mapa del disco (1 caracter = %d bloques; '.' libre, '+' parcial, '#' lleno):\n", group);
    for (int row = 0; row < cells; row += 64) {
        printf("  %7d |", row * group);
        for (int c = row; c < row + 64 && c < cells; c++) {
            int lo = c * group, hi = lo + group;
            if (hi > N) hi = N;
            if (group == 1) {
                if (s->owner[lo] < 0) putchar('.');
                else if (s->kind[lo] == K_INDEX) putchar('@');
                else putchar(file_symbol(s->owner[lo]));
            } else {
                int used = 0;
                for (int b = lo; b < hi; b++) if (s->owner[b] >= 0) used++;
                putchar(used == 0 ? '.' : (used == hi - lo ? '#' : '+'));
            }
        }
        printf("|\n");
    }
}

static void print_table(const Sim *s) {
    int shown = 0, limit = s->p.rows > 0 ? s->p.rows : s->nfiles;
    printf("  Archivos activos: %d  (mostrando los %d mas recientes)\n", s->active,
           s->active < limit ? s->active : limit);
    if (s->active == 0) return;
    printf("  %-4s %-3s %-12s %9s %8s  %s\n", "ID", "sim", "nombre", "tam(KB)", "bloques", "ubicacion en disco");
    for (int i = s->nfiles - 1; i >= 0 && shown < limit; i--) {
        const File *f = &s->files[i];
        if (!f->active) continue;
        char loc[420];
        describe_location(s, f, loc, sizeof loc);
        printf("  %-4d  %c  %-12s %9ld %8d  %s\n", f->id, file_symbol(f->id), f->name,
               (f->size_bytes + 1023) / 1024, f->n_data + f->n_idx, loc);
        shown++;
    }
    if (s->active > shown) printf("  ... (%d archivos mas; use --filas 0 para verlos todos)\n", s->active - shown);
}

static void print_frag_line(const Sim *s, const Sample *m) {
    (void)s;
    printf("  Fragmentacion externa: %.1f%%  (bloques libres=%d, huecos=%d, hueco mayor=%d bloques)\n",
           m->frag, m->free_blocks, m->holes, m->largest);
}

/*  Eventos de la simulacion   */

/* Crea un archivo. Devuelve false si no pudo (fin de la simulacion). */
static bool event_create(Sim *s) {
    if (s->nfiles == s->capfiles) {
        s->capfiles = s->capfiles ? s->capfiles * 2 : 64;
        s->files = realloc(s->files, (size_t)s->capfiles * sizeof *s->files);
        if (!s->files) die("sin memoria");
    }
    File *f = &s->files[s->nfiles];
    memset(f, 0, sizeof *f);
    f->id = s->nfiles + 1;
    snprintf(f->name, sizeof f->name, "archivo_%03d", f->id);
    f->size_bytes = rnd_range(s, s->p.min_kb, s->p.max_kb) * 1024;
    f->t_created = s->t;

    int nd, ni;
    blocks_needed(s, f->size_bytes, &nd, &ni);
    AllocResult r;
    if (s->p.mech == M_CONTIGUA) r = alloc_contiguous(s, f, nd);
    else if (s->p.mech == M_ENLAZADA) r = alloc_linked(s, f, nd);
    else r = alloc_indexed(s, f, nd, ni);

    if (r != AL_OK) {
        int holes, largest;
        scan_holes(s, &holes, &largest);
        printf("[t=%4d s] CREAR   %s (%ld KB) necesita %d bloques%s -> NO SE PUDO ASIGNAR\n", s->t, f->name,
               f->size_bytes / 1024, nd + ni, ni ? " (datos + indice)" : "");
        if (r == AL_NOSPACE)
            snprintf(s->end_reason, sizeof s->end_reason,
                     "espacio insuficiente: %s necesita %d bloques y solo hay %d libres",
                     f->name, nd + ni, s->free_blocks);
        else
            snprintf(s->end_reason, sizeof s->end_reason,
                     "la fragmentacion externa impide la asignacion contigua: %s necesita %d bloques "
                     "consecutivos, hay %d bloques libres pero el hueco mayor es de %d bloques (%d huecos)",
                     f->name, nd, s->free_blocks, largest, holes);
        return false;
    }
    s->nfiles++; s->active++; s->created++;
    f->active = true;

    char loc[420];
    describe_location(s, f, loc, sizeof loc);
    Sample m = record_sample(s);
    printf("[t=%4d s] CREAR   %s (%ld KB) -> %d bloques%s | %s | libres=%d (%.1f%%) | frag.ext=%.1f%%\n",
           s->t, f->name, f->size_bytes / 1024, f->n_data + f->n_idx,
           s->p.mech == M_ENLAZADA ? " (con puntero de 4 B en cada uno)" :
           (s->p.mech == M_INDEXADA ? " (datos + indice)" : ""),
           loc, s->free_blocks, 100.0 - util_percent(s), m.frag);
    return true;
}

static File *random_active_file(Sim *s) {
    if (s->active == 0) return NULL;
    long target = rnd_range(s, 0, s->active - 1), seen = 0;
    for (int i = 0; i < s->nfiles; i++) {
        if (!s->files[i].active) continue;
        if (seen++ == target) return &s->files[i];
    }
    return NULL;
}

static void event_delete(Sim *s) {
    File *f = random_active_file(s);
    if (!f) { printf("[t=%4d s] ELIMINAR (no hay archivos)\n", s->t); return; }
    char loc[420];
    describe_location(s, f, loc, sizeof loc);
    int nb = f->n_data + f->n_idx;
    printf("[t=%4d s] ELIMINAR %s (%ld KB, %d bloques) -> libera %s\n", s->t, f->name,
           f->size_bytes / 1024, nb, loc);
    free_file_blocks(s, f);
    f->active = false;
    s->active--; s->deleted++;
}

static void event_access(Sim *s) {
    File *f = random_active_file(s);
    if (!f) { printf("[t=%4d s] ACCESO  (no hay archivos)\n", s->t); return; }
    long pos = rnd_range(s, 0, f->size_bytes - 1);
    long logical;
    int phys;
    int acc = locate(s, f, pos, &logical, &phys);
    long idx_in_list = logical;
    if (idx_in_list >= f->n_data || f->data[idx_in_list] != phys)      /* contraste con el seguimiento por archivo */
        die("inconsistencia: bloque localizado");
    s->lookups++; s->acc_total += acc;
    if (acc > s->acc_max) s->acc_max = acc;
    printf("[t=%4d s] ACCESO  %s posicion logica %ld (byte) -> bloque logico %ld -> BLOQUE FISICO %d | accesos a disco: %d\n",
           s->t, f->name, pos, logical, phys, acc);
}

/*  Estadisticas finales    */

static void write_csv(const Sim *s) {
    FILE *fp = fopen("fragmentacion.csv", "w");
    if (!fp) { fprintf(stderr, "aviso: no se pudo escribir fragmentacion.csv\n"); return; }
    fprintf(fp, "t_s,bloques_libres,huecos,hueco_mayor,frag_externa_pct,utilizacion_pct\n");
    for (int i = 0; i < s->nhist; i++)
        fprintf(fp, "%d,%d,%d,%d,%.2f,%.2f\n", s->hist[i].t, s->hist[i].free_blocks, s->hist[i].holes,
                s->hist[i].largest, s->hist[i].frag, s->hist[i].util);
    fclose(fp);
}

static void print_final(Sim *s) {
    int holes, largest;
    scan_holes(s, &holes, &largest);
    int used = s->p.nblocks - s->free_blocks;
    long data_blocks = 0, idx_blocks = 0, active_bytes = 0, internal = 0;
    for (int i = 0; i < s->nfiles; i++) {
        const File *f = &s->files[i];
        if (!f->active) continue;
        data_blocks += f->n_data; idx_blocks += f->n_idx; active_bytes += f->size_bytes;
        long cap = (long)f->n_data * (s->p.mech == M_ENLAZADA ? s->p.block_bytes - PTR_SIZE : s->p.block_bytes);
        internal += cap - f->size_bytes;
    }
    printf("\n==================== ESTADISTICAS FINALES ====================\n");
    printf("Motivo de termino        : %s\n", s->end_reason);
    printf("Mecanismo / disco        : %s | %ld MB | bloques de %ld KB | %d bloques\n",
           MECH_NAME[s->p.mech], s->p.disk_mb, s->p.block_kb, s->p.nblocks);
    printf("Tiempo simulado          : %d s\n", s->t);
    printf("\n-- Utilizacion del disco --\n");
    printf("Bloques ocupados         : %d de %d (%.2f%%)   libres: %d (%.2f%%)\n", used, s->p.nblocks,
           util_percent(s), s->free_blocks, 100.0 - util_percent(s));
    printf("  de datos               : %ld bloques\n", data_blocks);
    if (s->p.mech == M_INDEXADA)
        printf("  de indice (overhead)   : %ld bloques (%.2f%% del disco)\n", idx_blocks,
               100.0 * (double)idx_blocks / (double)s->p.nblocks);
    if (s->p.mech == M_ENLAZADA)
        printf("  punteros (overhead)    : %ld bytes (%d B por bloque ocupado)\n", data_blocks * PTR_SIZE, PTR_SIZE);
    printf("Datos utiles almacenados : %.2f MB de %ld MB (%.2f%% del disco)\n",
           (double)active_bytes / (1024.0 * 1024.0), s->p.disk_mb,
           100.0 * (double)active_bytes / ((double)s->p.nblocks * (double)s->p.block_bytes));
    printf("Utilizacion maxima / prom: %.2f%% / %.2f%%\n", s->util_max, s->samples ? s->util_sum / (double)s->samples : 0.0);
    printf("Frag. interna (ultimo bloque de cada archivo): %ld bytes\n", internal);
    printf("\n-- Archivos --\n");
    printf("Creados: %ld | Eliminados: %ld | Activos al terminar: %d\n", s->created, s->deleted, s->active);
    printf("\n-- Fragmentacion externa --\n");
    printf("Final   : %.2f%% (huecos=%d, hueco mayor=%d bloques, libres=%d)\n",
           frag_percent(s->free_blocks, largest), holes, largest, s->free_blocks);
    printf("Maxima  : %.2f%%   Promedio: %.2f%%   (%ld muestras registradas en fragmentacion.csv)\n",
           s->frag_max, s->samples ? s->frag_sum / (double)s->samples : 0.0, s->samples);
    if (s->p.mech != M_CONTIGUA)
        printf("Nota    : en asignacion %s cualquier bloque libre es utilizable, por lo que la\n"
               "          fragmentacion externa no impide asignar archivos (solo se registra).\n", MECH_NAME[s->p.mech]);
    printf("\n-- Accesos para localizar bloques --\n");
    printf("Busquedas realizadas: %ld | Promedio de accesos: %.2f | Maximo: %ld\n", s->lookups,
           s->lookups ? (double)s->acc_total / (double)s->lookups : 0.0, s->acc_max);
    printf("===============================================================\n");
    write_csv(s);
}

/*  Parametros: lectura interactiva, linea de comandos y validacion  */

static bool read_line(char *buf, size_t n) {
    if (!fgets(buf, (int)n, stdin)) return false;
    buf[strcspn(buf, "\r\n")] = 0;
    return true;
}

static bool parse_long(const char *s, long *out) {
    while (isspace((unsigned char)*s)) s++;
    if (!*s) return false;
    char *e;
    errno = 0;
    long v = strtol(s, &e, 10);
    while (isspace((unsigned char)*e)) e++;
    if (errno || *e) return false;
    *out = v;
    return true;
}

static bool parse_double(const char *s, double *out) {
    char *e;
    errno = 0;
    double v = strtod(s, &e);
    if (errno || e == s || *e) return false;
    *out = v;
    return true;
}

static bool parse_mech(const char *s, Mech *m) {
    char t[32];
    size_t n = 0;
    while (*s && n < sizeof t - 1) t[n++] = (char)tolower((unsigned char)*s++);
    t[n] = 0;
    if (!strcmp(t, "contigua") || !strcmp(t, "c") || !strcmp(t, "1")) { *m = M_CONTIGUA; return true; }
    if (!strcmp(t, "enlazada") || !strcmp(t, "e") || !strcmp(t, "2")) { *m = M_ENLAZADA; return true; }
    if (!strcmp(t, "indexada") || !strcmp(t, "i") || !strcmp(t, "3")) { *m = M_INDEXADA; return true; }
    return false;
}

static long ask_long(const char *prompt, long lo, long hi) {
    char buf[128];
    for (;;) {
        printf("%s [%ld - %ld]: ", prompt, lo, hi);
        fflush(stdout);
        if (!read_line(buf, sizeof buf)) { fprintf(stderr, "\nEntrada finalizada sin completar los parametros.\n"); exit(1); }
        long v;
        if (parse_long(buf, &v) && v >= lo && v <= hi) return v;
        printf("  >> Valor invalido: debe ser un numero entero entre %ld y %ld.\n", lo, hi);
    }
}

static Mech ask_mech(void) {
    char buf[128];
    for (;;) {
        printf("Mecanismo de asignacion (1 = contigua, 2 = enlazada, 3 = indexada, o su nombre): ");
        fflush(stdout);
        if (!read_line(buf, sizeof buf)) { fprintf(stderr, "\nEntrada finalizada sin completar los parametros.\n"); exit(1); }
        Mech m;
        if (parse_mech(buf, &m)) return m;
        printf("  >> Opcion invalida: escriba contigua, enlazada, indexada (o 1, 2, 3).\n");
    }
}

static void derive(Params *p) {
    p->block_bytes = p->block_kb * 1024;
    p->nblocks = (int)(p->disk_mb * 1024 / p->block_kb);
    p->ptrs_per_block = p->block_bytes / PTR_SIZE;
}

static bool validate(const Params *p, char *err, size_t n) {
    long disk_kb = p->disk_mb * 1024;
    if (p->disk_mb < 1 || p->disk_mb > MAX_DISK_MB) { snprintf(err, n, "el tamano del disco debe estar entre 1 y %d MB", MAX_DISK_MB); return false; }
    if (p->block_kb < 1 || p->block_kb > MAX_BLOCK_KB) { snprintf(err, n, "el tamano de bloque debe estar entre 1 y %d KB", MAX_BLOCK_KB); return false; }
    if (disk_kb / p->block_kb < MIN_BLOCKS) { snprintf(err, n, "el disco debe tener al menos %d bloques (disco %ld KB / bloque %ld KB)", MIN_BLOCKS, disk_kb, p->block_kb); return false; }
    if (p->min_kb < 1) { snprintf(err, n, "el tamano minimo de archivo debe ser al menos 1 KB"); return false; }
    if (p->max_kb < p->min_kb) { snprintf(err, n, "el tamano maximo (%ld KB) no puede ser menor que el minimo (%ld KB)", p->max_kb, p->min_kb); return false; }
    if (p->max_kb > disk_kb) { snprintf(err, n, "el tamano maximo de archivo (%ld KB) no puede superar el disco (%ld KB)", p->max_kb, disk_kb); return false; }
    if (p->speed <= 0.0 || p->speed > 100000.0) { snprintf(err, n, "la velocidad debe estar entre 0 (exclusivo) y 100000"); return false; }
    return true;
}

static void usage(const char *prog) {
    printf("Uso: %s                                   (modo interactivo)\n"
           "     %s DISCO_MB BLOQUE_KB MECANISMO MIN_KB MAX_KB [opciones]\n\n"
           "  MECANISMO: contigua | enlazada | indexada\n"
           "  -v, --velocidad X   factor de velocidad (1 = tiempo real; 10 = diez veces mas rapido)\n"
           "  -s, --semilla N     semilla aleatoria para reproducir una simulacion\n"
           "  -f, --filas N       filas de la tabla de archivos a mostrar (0 = todas; defecto 12)\n"
           "  -h, --ayuda         muestra esta ayuda\n", prog, prog);
}

/* Devuelve true si todo esta correcto. */
static bool read_params(int argc, char **argv, Params *p) {
    p->speed = 1.0; p->seed = (uint64_t)time(NULL) ^ ((uint64_t)clock() << 20); p->rows = 12;
    const char *pos[5];
    int npos = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool has_arg = i + 1 < argc;
        if (!strcmp(a, "-h") || !strcmp(a, "--ayuda") || !strcmp(a, "--help")) { usage(argv[0]); exit(0); }
        else if (!strcmp(a, "-v") || !strcmp(a, "--velocidad")) {
            if (!has_arg || !parse_double(argv[++i], &p->speed)) { fprintf(stderr, "error: --velocidad requiere un numero\n"); return false; }
        } else if (!strcmp(a, "-s") || !strcmp(a, "--semilla")) {
            long v;
            if (!has_arg || !parse_long(argv[++i], &v) || v < 0) { fprintf(stderr, "error: --semilla requiere un entero >= 0\n"); return false; }
            p->seed = (uint64_t)v;
        } else if (!strcmp(a, "-f") || !strcmp(a, "--filas")) {
            long v;
            if (!has_arg || !parse_long(argv[++i], &v) || v < 0 || v > 100000) { fprintf(stderr, "error: --filas requiere un entero entre 0 y 100000\n"); return false; }
            p->rows = (int)v;
        } else if (a[0] == '-' && a[1] != 0 && !isdigit((unsigned char)a[1])) {
            fprintf(stderr, "error: opcion desconocida '%s'\n", a); return false;
        } else if (npos < 5) pos[npos++] = a;
        else { fprintf(stderr, "error: demasiados argumentos\n"); return false; }
    }
    char err[256];
    if (npos == 0) {                                   /* modo interactivo */
        printf("=== Simulador de asignacion de archivos ===\n");
        p->disk_mb = ask_long("Tamano del disco (MB)", 1, MAX_DISK_MB);
        for (;;) {
            p->block_kb = ask_long("Tamano de cada bloque (KB)", 1, MAX_BLOCK_KB);
            if (p->disk_mb * 1024 / p->block_kb >= MIN_BLOCKS) break;
            printf("  >> Con ese bloque el disco tendria menos de %d bloques; elija un bloque mas pequeno.\n", MIN_BLOCKS);
        }
        p->mech = ask_mech();
        p->min_kb = ask_long("Tamano MINIMO de los archivos (KB)", 1, p->disk_mb * 1024);
        p->max_kb = ask_long("Tamano MAXIMO de los archivos (KB)", p->min_kb, p->disk_mb * 1024);
    } else if (npos == 5) {                            /* modo por argumentos */
        if (!parse_long(pos[0], &p->disk_mb) || !parse_long(pos[1], &p->block_kb) ||
            !parse_long(pos[3], &p->min_kb) || !parse_long(pos[4], &p->max_kb)) {
            fprintf(stderr, "error: DISCO_MB, BLOQUE_KB, MIN_KB y MAX_KB deben ser numeros enteros\n"); return false;
        }
        if (!parse_mech(pos[2], &p->mech)) { fprintf(stderr, "error: mecanismo '%s' invalido (use contigua, enlazada o indexada)\n", pos[2]); return false; }
    } else {
        fprintf(stderr, "error: se esperaban 5 parametros (o ninguno para modo interactivo), se recibieron %d\n", npos);
        usage(argv[0]);
        return false;
    }
    if (!validate(p, err, sizeof err)) { fprintf(stderr, "error: %s\n", err); return false; }
    derive(p);
    return true;
}

/*  codigo main   */

static void sleep_until(const struct timespec *t0, double real_seconds) {
    for (;;) {
        if (g_stop) return;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double el = (double)(now.tv_sec - t0->tv_sec) + (double)(now.tv_nsec - t0->tv_nsec) / 1e9;
        double rem = real_seconds - el;
        if (rem <= 0) return;
        struct timespec ts;
        ts.tv_sec = (time_t)rem;
        ts.tv_nsec = (long)((rem - (double)ts.tv_sec) * 1e9);
        nanosleep(&ts, NULL);
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);  /* salida por linea: se ve en vivo aunque se use | tee o > archivo */
    Params p;
    memset(&p, 0, sizeof p);
    if (!read_params(argc, argv, &p)) return 2;

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);

    Sim *s = calloc(1, sizeof *s);
    if (!s) die("sin memoria");
    s->p = p;
    s->rng = p.seed;
    s->owner = xmalloc((size_t)p.nblocks * sizeof(int));
    s->next = xmalloc((size_t)p.nblocks * sizeof(int));
    s->kind = xmalloc((size_t)p.nblocks);
    for (int i = 0; i < p.nblocks; i++) { s->owner[i] = -1; s->next[i] = -1; s->kind[i] = K_FREE; }
    s->free_blocks = p.nblocks;
    snprintf(s->end_reason, sizeof s->end_reason, "interrumpida por el usuario (Ctrl+C)");

    printf("\n=== SIMULACION DE ASIGNACION DE ARCHIVOS ===\n");
    printf("Mecanismo         : %s\n", MECH_NAME[p.mech]);
    printf("Disco             : %ld MB = %ld KB | bloque = %ld KB (%ld bytes) | %d bloques\n",
           p.disk_mb, p.disk_mb * 1024, p.block_kb, p.block_bytes, p.nblocks);
    printf("Archivos          : entre %ld KB y %ld KB (tamano aleatorio)\n", p.min_kb, p.max_kb);
    if (p.mech == M_ENLAZADA)
        printf("Overhead          : puntero de %d B en cada bloque -> %ld bytes utiles por bloque\n", PTR_SIZE, p.block_bytes - PTR_SIZE);
    if (p.mech == M_INDEXADA)
        printf("Overhead          : bloque indice con %ld punteros (%ld datos + 1 al siguiente indice)\n", p.ptrs_per_block, p.ptrs_per_block - 1);
    printf("Eventos           : crear archivo cada %d s | desde t=%d s: eliminar + acceder cada %d s\n",
           CREATE_PERIOD, PERIODIC_START, PERIODIC_PERIOD);
    printf("Velocidad         : x%g | semilla: %llu | Ctrl+C para terminar y ver estadisticas\n\n",
           p.speed, (unsigned long long)p.seed);
    printf("[t=   0 s] Disco vacio: %d bloques libres\n", s->free_blocks);
    print_map(s);
    printf("\n");

    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bool running = true;
    for (s->t = 1; running; s->t++) {
        sleep_until(&t0, (double)s->t / p.speed);
        if (g_stop) { s->t--; break; }

        if (s->t % CREATE_PERIOD == 0) {
            if (!event_create(s)) break;   /* el motivo de termino lo escribe event_create */
        }
        if (s->t >= PERIODIC_START && (s->t - PERIODIC_START) % PERIODIC_PERIOD == 0) {
            event_delete(s);
            event_access(s);
            Sample m = record_sample(s);
            printf("[t=%4d s] ESTADO  ocupacion=%.1f%%\n", s->t, m.util);
            print_frag_line(s, &m);
            print_map(s);
            print_table(s);
            printf("\n");
        }
        verify(s);
    }

    if (g_stop) printf("\n[Interrumpido por el usuario]\n");
    else printf("\n*** FIN DE LA SIMULACION: %s ***\n", s->end_reason);
    printf("\nEstado final del disco:\n");
    print_map(s);
    print_table(s);
    print_final(s);

    for (int i = 0; i < s->nfiles; i++) { free(s->files[i].data); free(s->files[i].idx); }
    free(s->files); free(s->hist); free(s->owner); free(s->next); free(s->kind); free(s);
    return 0;
}
