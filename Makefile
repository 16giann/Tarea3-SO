# Tarea 3 SO - Simulador de asignacion de archivos
# Uso: make | make test | make asan | make clean

CC     = gcc
# Banderas exigidas por la rubrica
CFLAGS = -Wall -Wextra -std=c17
LIBS   = -lpthread

all: simulador

simulador: simulador.c
	$(CC) $(CFLAGS) -o $@ $< $(LIBS)

# Corre los tres mecanismos a alta velocidad (verifica consistencia interna en cada segundo simulado)
test: simulador
	./simulador 10 4 contigua 50 150 -v 1000 -s 1 -f 3
	./simulador 10 4 enlazada 50 150 -v 1000 -s 1 -f 3
	./simulador 10 4 indexada 50 150 -v 1000 -s 1 -f 3

# Deteccion de errores de memoria / comportamiento indefinido
asan: simulador.c
	$(CC) $(CFLAGS) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -o simulador_asan $< $(LIBS)
	./simulador_asan 10 4 indexada 50 150 -v 1000 -s 1 -f 3

clean:
	rm -f simulador simulador_asan fragmentacion.csv
	rm -rf *.dSYM

.PHONY: all test asan clean
