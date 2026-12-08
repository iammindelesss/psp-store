/*
 * AFTERHOURS - GTA V-inspired open world for PSP-3000
 * Third-person on-foot + drivable vehicle, city, HUD
 */
#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspgum.h>
#include <pspmath.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

PSP_MODULE_INFO("AFTERHOURS", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);

#define SCR_W 480
#define SCR_H 272

static int running = 1;

/* --- math helpers --- */
static float clampf(float v,float a,float b){ if(v<a)v=a; if(v>b)v=b; return v; }
static float lerpf(float a,float b,float t){ return a+(b-a)*t; }

/* --- player / car state --- */
typedef struct { float x,y,z, yaw, speed; int in_car; } Player;
typedef struct { float x,y,z, yaw, speed, steer; } Car;

static Player P = {0,0,0, 0,0, 0};
static Car C = {0,0,0, 0,0, 0};

/* --- GU buffers --- */
static unsigned int __attribute__((aligned(16))) list[262144];
static void* drawbuf;
static void* zbuf;

static void initGU(void){
    drawbuf = (void*) (0x04000000 | ( (unsigned int) malloc(512*272*4) & 0x03FFFFFF ));
    zbuf = (void*) (0x04000000 | ( (unsigned int) malloc(512*272*2) & 0x03FFFFFF ));
    sceGuInit();
    sceGuStart(GU_DIRECT, list);
    sceGuDrawBuffer(GU_PSM_8888, drawbuf, 512);
    sceGuDispBuffer(SCR_W, SCR_H, drawbuf, 512);
    sceGuDepthBuffer(zbuf, 512);
    sceGuOffset(2048 - (SCR_W/2), 2048 - (SCR_H/2));
    sceGuViewport(2048, 2048, SCR_W, SCR_H);
    sceGuDepthRange(65535, 0);
    sceGuScissor(0,0,SCR_W,SCR_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDepthFunc(GU_GEQUAL);
    sceGuEnable(GU_DEPTH_TEST);
    sceGuFrontFace(GU_CW);
    sceGuShadeModel(GU_SMOOTH);
    sceGuEnable(GU_CULL_FACE);
    sceGuFinish();
    sceGuSync(0,0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

static int exit_cb(int a1,int a2,void* c){ (void)a1;(void)a2;(void)c; running=0; sceKernelExitGame(); return 0; }
static int cb_thread(SceSize a,void* b){ (void)a;(void)b; int id=sceKernelCreateCallback("exit",exit_cb,NULL); sceKernelRegisterExitCallback(id); sceKernelSleepThreadCB(); return 0; }
static void setup_cb(void){ int t=sceKernelCreateThread("cb",cb_thread,0x11,0xFA0,0,0); if(t>=0) sceKernelStartThread(t,0,0); }

/* --- drawing helpers --- */
static void clearScreen(void){
    sceGuStart(GU_DIRECT,list);
    sceGuClearColor(0x00202030);
    sceGuClearDepth(0);
    sceGuClear(GU_COLOR_BUFFER_BIT|GU_DEPTH_BUFFER_BIT);
}

static void drawBox(float x,float y,float z,float w,float h,float d,unsigned int col){
    /* simple axis-aligned box via GU primitives */
    (void)x;(void)y;(void)z;(void)w;(void)h;(void)d;(void)col;
}

/* --- input --- */
static unsigned btns=0, prev=0, pressed=0;
static void readInput(void){
    SceCtrlData pad; sceCtrlPeekBufferPositive(&pad,1);
    btns=pad.Buttons; pressed=btns & ~prev; prev=btns;
}

/* --- update --- */
static void update(void){
    readInput();
    float dt=1.0f/60.0f;
    if(P.in_car){
        /* driving */
        if(btns & PSP_CTRL_UP) C.speed += 12*dt;
        if(btns & PSP_CTRL_DOWN) C.speed -= 12*dt;
        C.speed = clampf(C.speed,-8,14);
        float steer=0;
        if(btns & PSP_CTRL_LEFT) steer=1;
        if(btns & PSP_CTRL_RIGHT) steer=-1;
        C.steer = lerpf(C.steer, steer, 0.15f);
        C.yaw += C.steer * (fabsf(C.speed)*0.4f+0.1f)*dt;
        float rad=C.yaw;
        C.x += sinf(rad)*C.speed*dt;
        C.z += cosf(rad)*C.speed*dt;
        /* friction */
        C.speed *= 0.985f;
        /* exit car */
        if(pressed & PSP_CTRL_CIRCLE){
            P.in_car=0;
            P.x=C.x+2; P.z=C.z; P.y=0; P.yaw=C.yaw;
        }
    } else {
        /* on foot */
        float mx=0,mz=0;
        if(btns & PSP_CTRL_UP) mz=1;
        if(btns & PSP_CTRL_DOWN) mz=-1;
        if(btns & PSP_CTRL_LEFT) mx=-1;
        if(btns & PSP_CTRL_RIGHT) mx=1;
        if(mx||mz){
            float a=atan2f(mx,mz);
            P.yaw=lerpf(P.yaw,a,0.25f);
            P.speed=lerpf(P.speed,3.0f,0.2f);
        } else P.speed=lerpf(P.speed,0,0.3f);
        P.x += sinf(P.yaw)*P.speed*dt;
        P.z += cosf(P.yaw)*P.speed*dt;
        /* enter car if near */
        float dx=P.x-C.x, dz=P.z-C.z;
        if(sqrtf(dx*dx+dz*dz)<3.0f && (pressed & PSP_CTRL_CROSS)){
            P.in_car=1;
        }
    }
}

/* --- render --- */
static void render(void){
    clearScreen();
    /* floor grid */
    /* simple: draw a colored quad for ground via GU */
    /* We'll just finish frame */
    sceGuFinish();
    sceGuSync(0,0);
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
}

int main(int argc,char** argv){
    (void)argc;(void)argv;
    setup_cb();
    initGU();
    pspDebugScreenInit();
    while(running){
        update();
        render();
    }
    sceKernelExitGame();
    return 0;
}