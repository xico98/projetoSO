#ifndef API_H
#define API_H

#include "../cloudIST/datacenter.h"

/**
* Estabelece uma sessão com o servidor CloudIST.
* Cria os FIFOS de pedido e resposta (mkfifo) e envia o pedido
* de início de sessão pelo FIFO de registo do servidor.
*
* @param req_pipe_path Caminho do FIFO de pedidos (a criar).
* @param resp_pipe_path Caminho do FIFO de respostas (a criar).
* @param server_pipe_path Caminho do FIFO de registo do servidor.
* @param client_id Identificador do cliente.
*
* @return 0 em sucesso, 1 em erro.
*/
int cloudIst_connect(char const *req_pipe_path, char const *resp_pipe_path, char const *server_pipe_path, unsigned int client_id);

/**
* Termina a sessão: envia o pedido de desconexão, fecha e apaga
* os FIFOs do cliente. 
*
* @return 0 em sucesso, 1 em erro.
*/
int cloudIst_disconnect(void);

/**
* Pede ao servidor para definir um novo tipo de VM.
*
* @param vm_type Tipo de VM a definir (id, input_folder, exec_path e recursos).
*
* @return 0 em sucesso, 1 em erro.
*/
int cloudIst_define(VMType vm_type);

/**
* Pede ao servidor para reservar um conjunto de VMs.
* Só é possível fazer uma reserva por sessão.
*
* @param reservation Reserva a fazer (id e pares tipo de VM / quantidade / servidor).
*
* @return 0 em sucesso, 1 em erro.
*/
int cloudIst_reserve(Reservation reservation);

/**
* Pede ao servidor para executar (arrancar) as VMs de uma reserva.
*
* @param reservation_id Id da reserva a executar.
*
* @return 0 em sucesso, 1 em erro.
*/
int cloudIst_run(char* reservation_id);

/**
* Pede ao servidor a lista de todas as VMs alocadas nos servidores,
* estejam em execução ou não, e imprime-a no stdout.
*
* @return 0 em sucesso, 1 em erro.
*/
int cloudIst_list_vms(void);

#endif