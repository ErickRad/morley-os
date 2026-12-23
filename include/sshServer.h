/**
 * @file sshServer.h
 * @brief Servidor SSH.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Servidor SSH-2 para uma sessao por vez, sobre a UART.
 * | Aceita so curve25519-sha256, ssh-ed25519, chacha20-poly1305 e login por
 * chave publica do usuario root. Exige "strict kex" (protecao contra Terrapin).
 * Escrito para o Morley e sem auditoria externa; as primitivas sao do Monocypher.
 * @author Érick Radmann
 */
class SshServer {
public:
    /**
     * @brief Executa a sessao ja autenticada.
     * @param command comando de "ssh host comando", ou nullptr para shell interativo
     * @param hasTerminal true se o cliente pediu um terminal
     * @return codigo de saida enviado ao cliente
     * @author Érick Radmann
     */
    typedef u32 (*SessionFn)(const char* command, bool hasTerminal);

    /**
     * @brief Atende uma conexao e devolve a UART ao console.
     * @param session funcao que executa a sessao
     * @return nullptr, ou o motivo de nao ter iniciado
     * @author Érick Radmann
     */
    static const char* serve(SessionFn session);

    /**
     * @brief Le um byte da sessao sem esperar; envia antes o que estiver pendente.
     * @param out recebe o byte
     * @return false se nao havia nada
     * @author Érick Radmann
     */
    static bool tryGetChar(char* out);

    /**
     * @brief Envia um byte pela sessao (com buffer).
     * @param c caractere
     * @author Érick Radmann
     */
    static void putChar(char c);

    /**
     * @brief Envia o conteudo do buffer.
     * @author Érick Radmann
     */
    static void flush();

    /**
     * @brief Informa se a sessao continua aberta.
     * @return false depois que o cliente saiu ou a conexao falhou
     * @author Érick Radmann
     */
    static bool isOpen();
};
