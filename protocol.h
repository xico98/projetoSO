#ifndef PROTOCOL_H
#define PROTOCOL_H

#include "constants.h"

// OP_CODEs "Protocolo de pedidos-respostas"

#define OP_CONNECT 1
#define OP_DISCONNECT 2
#define OP_DEFINE 3
#define OP_RESERVE 4
#define OP_RUN 5
#define OP_LIST 6

// tamanho máx do nome de um FIFO (inclui o '\0')
#define MAX_PIPE_PATH 40

#endif