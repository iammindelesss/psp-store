/* AFTERHOURS - GTA-style open world for PSP-3000 */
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

static float clampf(float v,float a,float b){ if(v<a)v=a; if(v>b)v=b; return v; }
static float lerpf(float a,float b,float t){ return a+(b-a)*t; }

typedef struct { float x,y,z, yaw, speed; int in_car; } Player;
typedef struct { float x,y,z, yaw, speed, steer; } Car;

static Player P = {0,0,0,0,0,0};
static Car C = {20,0,20,0,0,0};

static unsigned int __attribute__((aligned(16))) list[262144];
static void* drawbuf;
static void* zbuf;

static void initGU(void){
    drawbuf = (void*) (0x04000000 | ((unsigned int)malloc(512*272*4)&0x03FFFFFF));
    zbuf = (void*) (0x04000000 | ((unsigned int)malloc(512*272*2)&0x03FFFFFF));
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

/* Vertex format */
typedef struct { float u,v; unsigned int color; float x,y,z; } Vertex;
#define VTYPE (GU_TEXTURE_32BITF|GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_3D)

static void drawCube(float x,float y,float z,float sx,float sy,float sz,unsigned int col){
    /* 12 triangles */
    static const float v[8][3] = {
        {-1,-1,-1},{1,-1,-1},{1,1,-1},{-1,1,-1},
        {-1,-1,1},{1,-1,1},{1,1,1},{-1,1,1}
    };
    static const int idx[12][3] = {
        {0,1,2},{0,2,3},{4,6,5},{4,7,6},
        {0,4,5},{0,5,1},{3,2,6},{3,6,7},
        {0,3,7},{0,7,4},{1,5,6},{1,6,2}
    };
    Vertex* verts = (Vertex*)sceGuGetMemory(36*sizeof(Vertex));
    int i;
    for(i=0;i<12;i++){
        int a=idx[i][0],b=idx[i][1],c=idx[i][2];
        verts[i*3+0].u=0;verts[i*3+0].v=0;verts[i*3+0].color=col;
        verts[i*3+0].x=x+v[a][0]*sx;verts[i*3+0].y=y+v[a][1]*sy;verts[i*3+0].z=z+v[a][2]*sz;
        verts[i*3+1].u=0;verts[i*3+1].v=0;verts[i*3+1].color=col;
        verts[i*3+1].x=x+v[b][0]*sx;verts[i*3+1].y=y+v[b][1]*sy;verts[i*3+1].z=z+v[b][2]*sz;
        verts[i*3+2].u=0;verts[i*3+2].v=0;verts[i*3+2].color=col;
        verts[i*3+2].x=x+v[c][0]*sx;verts[i*3+2].y=y+v[c][1]*sy;verts[i*3+2].z=z+v[c][2]*sz;
    }
    sceGuDrawArray(GU_TRIANGLES,VTYPE,GU_INDEX_16BIT?0:36,0,verts);
}

static unsigned btns=0, prev=0, pressed=0;
static void readInput(void){
    SceCtrlData pad; sceCtrlPeekBufferPositive(&pad,1);
    btns=pad.Buttons; pressed=btns & ~prev; prev=btns;
}

static void update(void){
    readInput();
    float dt=1.0f/60.0f;
    if(P.in_car){
        if(btns & PSP_CTRL_UP) C.speed += 15*dt;
        if(btns & PSP_CTRL_DOWN) C.speed -= 15*dt;
        C.speed = clampf(C.speed,-6,18);
        float steer=0;
        if(btns & PSP_CTRL_LEFT) steer=1;
        if(btns & PSP_CTRL_RIGHT) steer=-1;
        C.steer = lerpf(C.steer, steer, 0.2f);
        C.yaw += C.steer*(fabsf(C.speed)*0.5f+0.2f)*dt;
        C.x += sinf(C.yaw)*C.speed*dt;
        C.z += cosf(C.yaw)*C.speed*dt;
        C.speed *= 0.98f;
        if(pressed & PSP_CTRL_CIRCLE){ P.in_car=0; P.x=C.x+3; P.z=C.z; P.y=0; P.yaw=C.yaw; }
    } else {
        float mx=0,mz=0;
        if(btns & PSP_CTRL_UP) mz=1;
        if(btns & PSP_CTRL_DOWN) mz=-1;
        if(btns & PSP_CTRL_LEFT) mx=-1;
        if(btns & PSP_CTRL_RIGHT) mx=1;
        if(mx||mz){ float a=atan2f(mx,mz); P.yaw=lerpf(P.yaw,a,0.25f); P.speed=lerpf(P.speed,4.0f,0.2f);}
        else P.speed=lerpf(P.speed,0,0.3f);
        P.x += sinf(P.yaw)*P.speed*dt;
        P.z += cosf(P.yaw)*P.speed*dt;
        float dx=P.x-C.x, dz=P.z-C.z;
        if(sqrtf(dx*dx+dz*dz)<4.0f && (pressed & PSP_CTRL_CROSS)){ P.in_car=1; }
    }
}

static void render(void){
    sceGuStart(GU_DIRECT, list);
    sceGuClearColor(0x00304060);
    sceGuClearDepth(0);
    sceGuClear(GU_COLOR_BUFFER_BIT|GU_DEPTH_BUFFER_BIT);

    /* camera */
    float px,py,pz;
    if(P.in_car){ px=C.x; py=2; pz=C.z; }
    else { px=P.x; py=1.5f; pz=P.z; }
    float yaw = P.in_car? C.yaw : P.yaw;
    ScePspFVector3 eye = { px - sinf(yaw)*8, py+5, pz - cosf(yaw)*8 };
    ScePspFVector3 center = { px, py, pz };
    ScePspFVector3 up = {0,1,0};
    ScePspFMatrix4 view, proj;
    gumLookAt(&view, &eye, &center, &up);
    gumPerspective(&proj, 75.0f, 480.0f/272.0f, 1.0f, 500.0f);
    sceGumMatrixMode(GU_PROJECTION);
    sceGumLoadMatrix(&proj);
    sceGumMatrixMode(GU_VIEW);
    sceGumLoadMatrix(&view);
    sceGumMatrixMode(GU_MODEL);
    sceGumLoadIdentity();

    /* ground */
    drawCube(0,-1,0, 200,0.5f,200, 0x00408040);
    /* buildings */
    int i,j;
    for(i=-4;i<=4;i++) for(j=-4;j<=4;j++){
        if(i==0 && j==0) continue;
        float h = 4 + ( (i*7+j*13)%5 )*3;
        drawCube(i*25, h/2, j*25, 6, h/2, 6, 0x00808090);
    }
    /* car */
    drawCube(C.x, 1, C.z, 2,1,3.5f, 0x002040c0);
    /* player on foot */
    if(!P.in_car) drawCube(P.x,1,P.z,0.5f,1,0.5f,0x00c0a040);

    sceGuFinish();
    sceGuSync(0,0);
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
}

int main(int argc,char** argv){
    (void)argc;(void)argv;
    setup_cb();
    initGU();
    while(running){
        update();
        render();
    }
    sceKernelExitGame();
    return 0;
}