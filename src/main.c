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

static int running=1;
static int exit_cb(int a,int b,void*c){(void)a;(void)b;(void)c;running=0;sceKernelExitGame();return 0;}
static int cb_thread(SceSize a,void*b){(void)a;(void)b;int id=sceKernelCreateCallback("exit",exit_cb,NULL);sceKernelRegisterExitCallback(id);sceKernelSleepThreadCB();return 0;}
static void setup_cb(void){int t=sceKernelCreateThread("cb",cb_thread,0x11,0xFA0,0,0);if(t>=0)sceKernelStartThread(t,0,0);}

static unsigned int __attribute__((aligned(16))) list[262144];
static void* drawbuf; static void* zbuf;
static void initGU(void){
    sceDisplaySetMode(0,SCR_W,SCR_H);
    drawbuf=(void*)(0x04000000|((unsigned int)malloc(512*272*4)&0x03FFFFFF));
    zbuf=(void*)(0x04000000|((unsigned int)malloc(512*272*2)&0x03FFFFFF));
    sceGuInit();
    sceGuStart(GU_DIRECT,list);
    sceGuDrawBuffer(GU_PSM_8888,drawbuf,512);
    sceGuDispBuffer(SCR_W,SCR_H,drawbuf,512);
    sceGuDepthBuffer(zbuf,512);
    sceGuOffset(2048-(SCR_W/2),2048-(SCR_H/2));
    sceGuViewport(2048,2048,SCR_W,SCR_H);
    sceGuDepthRange(65535,0);
    sceGuScissor(0,0,SCR_W,SCR_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDepthFunc(GU_GEQUAL);
    sceGuEnable(GU_DEPTH_TEST);
    sceGuFrontFace(GU_CW);
    sceGuShadeModel(GU_SMOOTH);
    sceGuEnable(GU_CULL_FACE);
    sceGuFinish(); sceGuSync(0,0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

typedef struct{float u,v;unsigned int color;float x,y,z;}Vertex;
#define VTYPE (GU_TEXTURE_32BITF|GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_3D)
static void drawCube(float x,float y,float z,float sx,float sy,float sz,unsigned int col){
    static const float v[8][3]={{-1,-1,-1},{1,-1,-1},{1,1,-1},{-1,1,-1},{-1,-1,1},{1,-1,1},{1,1,1},{-1,1,1}};
    static const int idx[12][3]={{0,1,2},{0,2,3},{4,6,5},{4,7,6},{0,4,5},{0,5,1},{3,2,6},{3,6,7},{0,3,7},{0,7,4},{1,5,6},{1,6,2}};
    Vertex*verts=(Vertex*)sceGuGetMemory(36*sizeof(Vertex));
    int i;
    for(i=0;i<12;i++){int a=idx[i][0],b=idx[i][1],c=idx[i][2];
        verts[i*3+0].u=0;verts[i*3+0].v=0;verts[i*3+0].color=col;verts[i*3+0].x=x+v[a][0]*sx;verts[i*3+0].y=y+v[a][1]*sy;verts[i*3+0].z=z+v[a][2]*sz;
        verts[i*3+1].u=0;verts[i*3+1].v=0;verts[i*3+1].color=col;verts[i*3+1].x=x+v[b][0]*sx;verts[i*3+1].y=y+v[b][1]*sy;verts[i*3+1].z=z+v[b][2]*sz;
        verts[i*3+2].u=0;verts[i*3+2].v=0;verts[i*3+2].color=col;verts[i*3+2].x=x+v[c][0]*sx;verts[i*3+2].y=y+v[c][1]*sy;verts[i*3+2].z=z+v[c][2]*sz;}
    sceGuDrawArray(GU_TRIANGLES,VTYPE,36,0,verts);
}

static unsigned btns=0,prev=0,pressed=0;
static void readInput(void){SceCtrlData pad;sceCtrlPeekBufferPositive(&pad,1);btns=pad.Buttons;pressed=btns&~prev;prev=btns;}
static float clampf(float v,float a,float b){if(v<a)v=a;if(v>b)v=b;return v;}
static float lerpf(float a,float b,float t){return a+(b-a)*t;}

int main(int argc,char**argv){
    (void)argc;(void)argv;
    setup_cb();
    initGU();
    pspDebugScreenInit();
    float ang=0;
    while(running){
        readInput();
        if(pressed&PSP_CTRL_START) running=0;
        sceGuStart(GU_DIRECT,list);
        sceGuClearColor(0x00203050);sceGuClear(GU_COLOR_BUFFER_BIT|GU_DEPTH_BUFFER_BIT);
        ScePspFMatrix4 proj,view; gumPerspective(&proj,75.0f,480.0f/272.0f,1.0f,100.0f);
        sceGumMatrixMode(GU_PROJECTION);sceGumLoadMatrix(&proj);
        ScePspFVector3 eye={0,0,12},cen={0,0,0},up={0,1,0}; gumLookAt(&view,&eye,&cen,&up);
        sceGumMatrixMode(GU_VIEW);sceGumLoadMatrix(&view);
        sceGumMatrixMode(GU_MODEL);sceGumLoadIdentity();
        ScePspFVector3 r={ang,ang*0.7f,0};sceGumRotateXYZ(&r);
        drawCube(0,0,0,2,2,2,0x00ff4040);
        sceGuFinish();sceGuSync(0,0);sceDisplayWaitVblankStart();sceGuSwapBuffers();
        ang+=0.03f;
        pspDebugScreenSetXY(0,0);pspDebugScreenPuts("AFTERHOURS BOOT OK");
    }
    sceKernelExitGame();return 0;
}