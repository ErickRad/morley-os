/**
 * @file commands.h
 * @brief Commands kept outside shell.cpp; each one is documented where it is written.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/* shell/textCommands.cpp */
void cmdSort(u32 argc, char* argv[]);
void cmdUniq(u32 argc, char* argv[]);
void cmdCut(u32 argc, char* argv[]);
void cmdTr(u32 argc, char* argv[]);
void cmdSed(u32 argc, char* argv[]);
void cmdLines(u32 argc, char* argv[]);
void cmdTee(u32 argc, char* argv[]);
void cmdCmp(u32 argc, char* argv[]);
void cmdDu(u32 argc, char* argv[]);
void cmdPath(u32 argc, char* argv[]);
void cmdFile(u32 argc, char* argv[]);
void cmdChmod(u32 argc, char* argv[]);
void cmdChown(u32 argc, char* argv[]);
void cmdSum(u32 argc, char* argv[]);
void cmdBase64(u32 argc, char* argv[]);
void cmdSeq(u32 argc, char* argv[]);
void cmdLess(u32 argc, char* argv[]);
void cmdNano(u32 argc, char* argv[]);

/* shell/systemCommands.cpp */
void cmdId(u32 argc, char* argv[]);
void cmdSu(u32 argc, char* argv[]);
void cmdSudo(u32 argc, char* argv[]);
void cmdPasswd(u32 argc, char* argv[]);
void cmdWho(u32 argc, char* argv[]);
void cmdSh(u32 argc, char* argv[]);
void cmdTime(u32 argc, char* argv[]);
void cmdWatch(u32 argc, char* argv[]);
void cmdXargs(u32 argc, char* argv[]);
void cmdTrue(u32 argc, char* argv[]);
void cmdTest(u32 argc, char* argv[]);
void cmdMan(u32 argc, char* argv[]);
void cmdTop(u32 argc, char* argv[]);
void cmdSelftest(u32 argc, char* argv[]);
void cmdPgrep(u32 argc, char* argv[]);
void cmdLogger(u32 argc, char* argv[]);
void cmdDate(u32 argc, char* argv[]);
void cmdCpu(u32 argc, char* argv[]);
void cmdLsblk(u32 argc, char* argv[]);
void cmdPoweroff(u32 argc, char* argv[]);

/* shell/hardwareCommands.cpp */
void cmdAdc(u32 argc, char* argv[]);
void cmdPwm(u32 argc, char* argv[]);
void cmdI2cDetect(u32 argc, char* argv[]);
void cmdI2cGet(u32 argc, char* argv[]);
void cmdI2cSet(u32 argc, char* argv[]);
void cmdSensors(u32 argc, char* argv[]);
void cmdLshw(u32 argc, char* argv[]);

/* shell/networkCommands.cpp */
void cmdPing(u32 argc, char* argv[]);
void cmdTraceroute(u32 argc, char* argv[]);
void cmdHost(u32 argc, char* argv[]);
void cmdNtpdate(u32 argc, char* argv[]);
void cmdIfconfig(u32 argc, char* argv[]);
void cmdRoute(u32 argc, char* argv[]);
void cmdArp(u32 argc, char* argv[]);
void cmdNetstat(u32 argc, char* argv[]);
void cmdWget(u32 argc, char* argv[]);
void cmdNc(u32 argc, char* argv[]);
void cmdBluetooth(u32 argc, char* argv[]);
void cmdWeb(u32 argc, char* argv[]);

/**
 * @brief Contents of /bin/command.
 * @param index position in the command table
 * @author Érick Radmann
 */
void readBin(u32 index);

/**
 * @brief Sets the clock.
 * @param seconds seconds since 1970, UTC
 * @author Érick Radmann
 */
void setClock(u32 seconds);

/**
 * @brief Turns the web page on at boot, if it was on.
 * @author Érick Radmann
 */
void startSavedWeb();
