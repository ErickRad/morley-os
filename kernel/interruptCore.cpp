#include "threadContext.h"
#include "scheduler.h"
#include "timerDriver.h"

/* scratch buffers referenciados pelo trampolim assembly em bootAsm.S */
extern "C" ThreadContext isrScratchCore0;
extern "C" ThreadContext isrScratchCore1;

ThreadContext isrScratchCore0;
ThreadContext isrScratchCore1;

static inline u32 getCurrentCoreId() {
    u32 coreId;
    __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));
    return coreId;
}

/* Chamado pelo trampolim assembly (_level1InterruptVector) com o contexto
 * completo do codigo interrompido ja salvo em interruptedCtx (que aponta
 * para isrScratchCoreN). Aqui decidimos o que fazer e, se necessario,
 * trocamos o CONTEUDO do scratch pelo contexto da proxima thread - o
 * trampolim assembly restaura o que estiver la ao final, entao a troca
 * de thread "acontece" apenas escrevendo em cima desse buffer. */
extern "C" void interruptDispatchLevel1(ThreadContext* interruptedCtx) {
    u32 coreId = getCurrentCoreId();

    /* neste kernel didatico, a unica fonte de IRQ nivel 1 e o timer do
       scheduler; caso voce adicione mais fontes (UART RX por interrupcao,
       GPIO, etc), verifique aqui o registrador INT_ST correspondente
       para identificar a origem antes de despachar. */
    TimerDriver::acknowledgeAndRearm();

    Scheduler::onTimerTickFromIsr(interruptedCtx, coreId);
}
