#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspctrl.h>

PSP_MODULE_INFO("AFTERHOURS_BOOT", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);

static int running=1;
static int exit_cb(int a,int b,void*c){(void)a;(void)b;(void)c;running=0;sceKernelExitGame();return 0;}
static int cb_thread(SceSize a,void*b){(void)a;(void)b;int id=sceKernelCreateCallback("exit",exit_cb,NULL);sceKernelRegisterExitCallback(id);sceKernelSleepThreadCB();return 0;}
static void setup_cb(void){int t=sceKernelCreateThread("cb",cb_thread,0x11,0xFA0,0,0);if(t>=0)sceKernelStartThread(t,0,0);}

int main(int argc,char**argv){
    (void)argc;(void)argv;
    setup_cb();
    pspDebugScreenInit();
    pspDebugScreenSetTextColor(0xFFFFFFFF);
    pspDebugScreenClear();
    pspDebugScreenPrintf("AFTERHOURS BOOT OK\n");
    pspDebugScreenPrintf("Press START to exit.\n");
    while(running){
        SceCtrlData pad; sceCtrlPeekBufferPositive(&pad,1);
        if(pad.Buttons & PSP_CTRL_START) running=0;
        sceDisplayWaitVblankStart();
    }
    sceKernelExitGame();
    return 0;
}
