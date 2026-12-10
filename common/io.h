#ifndef IO_H
#define IO_H

#include <stddef.h>

/**
* Escreve exatamente n bytes de buf para fd.
* Repete se for interrompido por um sinal (EINTR).
* 
* @param fd Descritor onde escrever.
* @param buf Bytes a escrever.
* @param n Número de bytes a escrever.
*
* @return 0 em sucesso.
* @return -1 em erro (por exemplo, o outro lado fechou o pipe).
*/
int write_all(int fd, const void *buf, size_t n);

/**
* Lê exatamente n bytes de fd para buf.
* Repete se for interrompido por um sinal (EINTR).
*
* @param fd Descritor de onde ler.
* @param buf Buffer onde guardar os bytes lidos.
* @param n Número de bytes a ler.
*
* @return 0 em sucesso (foram lidos os n bytes).
* @return 1 se encontrou EOF (o outro lado fechou o pipe).
* @return -1 em erro. 
*/
int read_all(int fd, void *buf, size_t n);

#endif