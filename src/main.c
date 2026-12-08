/* AFTERHOURS - GTA-style open world for PSP-3000 */
#include <pspkernel.h>
#include <pspiofilemgr.h>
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
static int paused = 0;
static int inMenu = 1;
static int menuSel = 0;
static int missionProgress = 0;
static int missionCompleted = 0;
static int cpDone[3] = {0,0,0};
static const float cpX[3]={25,-25,0}, cpZ[3]={25,-25,-30};
/* control remapping */
enum { A_FWD, A_BACK, A_LEFT, A_RIGHT, A_ACCEL, A_BRAKE, A_ENTER, A_PAUSE, NACT };
static unsigned actBtn[NACT] = { PSP_CTRL_UP, PSP_CTRL_DOWN, PSP_CTRL_LEFT, PSP_CTRL_RIGHT,
    PSP_CTRL_CROSS, PSP_CTRL_SQUARE, PSP_CTRL_CIRCLE, PSP_CTRL_START };
static const unsigned actDef[NACT] = { PSP_CTRL_UP, PSP_CTRL_DOWN, PSP_CTRL_LEFT, PSP_CTRL_RIGHT,
    PSP_CTRL_CROSS, PSP_CTRL_SQUARE, PSP_CTRL_CIRCLE, PSP_CTRL_START };
static const char* actName[NACT] = { "Move Fwd", "Move Back", "Turn Left", "Turn Right",
    "Accelerate", "Brake/Rev", "Enter/Exit", "Pause" };
static int settingsMode = 0;
static int diagMode = 0;
static int settingsSel = 0;
static int remapping = -1;
static int pause_sel = 0;
static int money = 500;
static int frame = 0;

static float clampf(float v,float a,float b){ if(v<a)v=a; if(v>b)v=b; return v; }
static float lerpf(float a,float b,float t){ return a+(b-a)*t; }

typedef struct { float x,y,z, yaw, speed; int in_car; } Player;
typedef struct { float x,y,z, yaw, speed, steer; } Car;

static Player P = {0,0,0,0,0,0};
static Car C = {20,0,20,0,0,0};
static float camX=0,camY=8,camZ=-8, camYaw=0;

static unsigned int __attribute__((aligned(16))) list[262144];
static void* drawbuf;
static void* zbuf;

static void initGU(void){
    drawbuf = (void*) (0x04000000 | ((unsigned int)malloc(512*272*4)&0x03FFFFFF));
    zbuf = (void*) (0x04000000 | ((unsigned int)malloc(512*272*2)&0x03FFFFFF));
    sceDisplaySetMode(0,SCR_W,SCR_H);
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

typedef struct { float u,v; unsigned int color; float x,y,z; } Vertex;
#define VTYPE (GU_TEXTURE_32BITF|GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_3D)

static void drawCube(float x,float y,float z,float sx,float sy,float sz,unsigned int col){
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
    sceGuDrawArray(GU_TRIANGLES,VTYPE,36,0,verts);
}

static unsigned btns=0, prev=0, pressed=0;
static void readInput(void){
    SceCtrlData pad; sceCtrlPeekBufferPositive(&pad,1);
    btns=pad.Buttons; pressed=btns & ~prev; prev=btns;
}

static int buildingAt(float x,float z){
    int i,j;
    for(i=-4;i<=4;i++) for(j=-4;j<=4;j++){
        if(i==0 && j==0) continue;
        float bx=i*25.0f, bz=j*25.0f;
        if(fabsf(x-bx)<7 && fabsf(z-bz)<7) return 1;
    }
    return 0;
}

static void update(void){
    readInput();
    if(inMenu){
        if(pressed & PSP_CTRL_UP && menuSel>0) menuSel--;
        if(pressed & PSP_CTRL_DOWN && menuSel<3) menuSel++;
        if(pressed & PSP_CTRL_CROSS){
            if(menuSel==0) inMenu=0;
            else if(menuSel==1) settingsMode=1;
            else if(menuSel==2) settingsMode=1;
            else diagMode=1;
        }
        return;
    }
    if(diagMode && (pressed & PSP_CTRL_CIRCLE)){ diagMode=0; return; }
    if(pressed & PSP_CTRL_SELECT){ settingsMode = !settingsMode; settingsSel=0; remapping=-1; }
    if((btns & PSP_CTRL_LTRIGGER) && (btns & PSP_CTRL_RTRIGGER) && (pressed & PSP_CTRL_START)) diagMode = !diagMode;
    if(pressed & actBtn[A_PAUSE]){ paused = !paused; pause_sel=0; }
    if(paused){
        if(pressed & PSP_CTRL_UP && pause_sel>0) pause_sel--;
        if(pressed & PSP_CTRL_DOWN && pause_sel<1) pause_sel++;
        if(pressed & PSP_CTRL_CROSS){
            if(pause_sel==0) paused=0;
            else { running=0; }
        }
        return;
    }
    if(settingsMode){
        if(remapping>=0){
            /* listen for a button */
            if(pressed){
                /* find which button */
                unsigned b = pressed;
                /* conflict check */
                int conflict=-1, k;
                for(k=0;k<NACT;k++) if(k!=remapping && actBtn[k]==b){ conflict=k; break; }
                if(conflict>=0){
                    /* swap */
                    actBtn[conflict]=actBtn[remapping];
                }
                actBtn[remapping]=b;
                remapping=-1;
                /* save */
                { sceIoMkdir("ms0:/PSP/GAME",0777); sceIoMkdir("ms0:/PSP/GAME/AFTERHOURS",0777);
                  FILE*f=fopen("ms0:/PSP/GAME/AFTERHOURS/controls.cfg","w");
                  if(f){ int k; for(k=0;k<NACT;k++) fprintf(f,"%u\n",actBtn[k]); fclose(f); } }
            }
            if(pressed & PSP_CTRL_CIRCLE){ remapping=-1; }
            return;
        }
        if(pressed & PSP_CTRL_UP && settingsSel>0) settingsSel--;
        if(pressed & PSP_CTRL_DOWN && settingsSel<NACT) settingsSel++;
        if(pressed & PSP_CTRL_CROSS){
            if(settingsSel<NACT) remapping=settingsSel;
            else {
                /* restore defaults */
                int k; for(k=0;k<NACT;k++) actBtn[k]=actDef[k];
            }
        }
        if(pressed & PSP_CTRL_CIRCLE){ settingsMode=0; }
        return;
    }
    float dt=1.0f/60.0f;
    if(P.in_car){
        if(btns & actBtn[A_ACCEL]) C.speed += 16*dt;
        if(btns & actBtn[A_BRAKE]) C.speed -= 16*dt;
        C.speed = clampf(C.speed,-7,20);
        float steer=0;
        if(btns & actBtn[A_LEFT]) steer=1;
        if(btns & actBtn[A_RIGHT]) steer=-1;
        C.steer = lerpf(C.steer, steer, 0.22f);
        C.yaw += C.steer*(fabsf(C.speed)*0.55f+0.25f)*dt;
        float nx=C.x+sinf(C.yaw)*C.speed*dt;
        float nz=C.z+cosf(C.yaw)*C.speed*dt;
        if(nx>205) nx=205; if(nx<-205) nx=-205;
        if(nz>205) nz=205; if(nz<-205) nz=-205;
        if(!buildingAt(nx,nz)){ C.x=nx; C.z=nz; }
        else { C.speed *= -0.3f; }
        C.speed *= 0.975f;
        if(pressed & actBtn[A_ENTER]){ P.in_car=0; P.x=C.x+3; P.z=C.z; P.y=0; P.yaw=C.yaw; }
    } else {
        float mx=0,mz=0;
        if(btns & actBtn[A_FWD]) mz=1;
        if(btns & actBtn[A_BACK]) mz=-1;
        if(btns & actBtn[A_LEFT]) mx=-1;
        if(btns & actBtn[A_RIGHT]) mx=1;
        if(mx||mz){ float a=atan2f(mx,mz); P.yaw=lerpf(P.yaw,a,0.28f); P.speed=lerpf(P.speed,4.5f,0.22f);}
        else P.speed=lerpf(P.speed,0,0.32f);
        float nx=P.x+sinf(P.yaw)*P.speed*dt;
        float nz=P.z+cosf(P.yaw)*P.speed*dt;
        /* world bounds */
        if(nx>210) nx=210; if(nx<-210) nx=-210;
        if(nz>210) nz=210; if(nz<-210) nz=-210;
        if(!buildingAt(nx,nz)){ P.x=nx; P.z=nz; }
        float dx=P.x-C.x, dz=P.z-C.z;
        if(sqrtf(dx*dx+dz*dz)<4.5f && (pressed & actBtn[A_ACCEL])){ P.in_car=1; }
    }
    /* mission checkpoints */
    if(!P.in_car){
        int k;
        for(k=0;k<3;k++){
            if(!cpDone[k]){
                float dx=P.x-cpX[k], dz=P.z-cpZ[k];
                if(sqrtf(dx*dx+dz*dz)<4){ cpDone[k]=1; missionProgress++; if(missionProgress>=3 && !missionCompleted){ missionCompleted=1; money+=500; } }
            }
        }
    }
    frame++;
}

static void render(void){
    sceGuStart(GU_DIRECT, list);
    if(inMenu){
        sceGuClearColor(0x00002040); sceGuClear(GU_COLOR_BUFFER_BIT|GU_DEPTH_BUFFER_BIT);
        pspDebugScreenInit(); pspDebugScreenSetXY(18,10); pspDebugScreenPuts("AFTERHOURS");
        const char* opts[4]={"Play","Settings","Controls","Rendering Diagnostics"};
        int i;
        for(i=0;i<4;i++){ pspDebugScreenSetXY(18,10+i); char b[64]; sprintf(b,"%s %s", menuSel==i?">":" ", opts[i]); pspDebugScreenPuts(b); }
        sceGuFinish(); sceGuSync(0,0); sceDisplayWaitVblankStart(); sceGuSwapBuffers();
        return;
    }
    if(diagMode){
        sceGuClearColor(0x00101020); sceGuClear(GU_COLOR_BUFFER_BIT|GU_DEPTH_BUFFER_BIT);
        ScePspFMatrix4 proj, view, model;
        gumPerspective(&proj, 75.0f, 480.0f/272.0f, 1.0f, 100.0f);
        sceGumMatrixMode(GU_PROJECTION); sceGumLoadMatrix(&proj);
        ScePspFVector3 eye={0,0,12}, cen={0,0,0}, up={0,1,0};
        gumLookAt(&view,&eye,&cen,&up);
        sceGumMatrixMode(GU_VIEW); sceGumLoadMatrix(&view);
        sceGumMatrixMode(GU_MODEL); sceGumLoadIdentity();
        /* rotating six-colour cube */
        ScePspFVector3 rot={frame*0.02f, frame*0.03f, 0};
        sceGumRotateXYZ(&rot);
        {
            /* face vertex sets for unit cube */
            static const float F[6][4][3] = {
                {{-1,-1,1},{1,-1,1},{1,1,1},{-1,1,1}},
                {{1,-1,-1},{-1,-1,-1},{-1,1,-1},{1,1,-1}},
                {{-1,-1,-1},{-1,-1,1},{-1,1,1},{-1,1,-1}},
                {{1,-1,1},{1,-1,-1},{1,1,-1},{1,1,1}},
                {{-1,1,1},{1,1,1},{1,1,-1},{-1,1,-1}},
                {{-1,-1,-1},{1,-1,-1},{1,-1,1},{-1,-1,1}}
            };
            static const unsigned FC[6] = {0x000000ff,0x0000ff00,0x00ff0000,0x0000ffff,0x00ffff00,0x00ff00ff};
            int f;
            for(f=0;f<6;f++){
                Vertex* v=(Vertex*)sceGuGetMemory(6*sizeof(Vertex));
                int t;
                /* tri1: 0,1,2 ; tri2: 0,2,3 */
                int tri[6]={0,1,2,0,2,3};
                for(t=0;t<6;t++){
                    int vi=tri[t];
                    v[t].u=0;v[t].v=0;v[t].color=FC[f];
                    v[t].x=F[f][vi][0]*2; v[t].y=F[f][vi][1]*2; v[t].z=F[f][vi][2]*2;
                }
                sceGuDrawArray(GU_TRIANGLES,VTYPE,6,0,v);
            }
        }
        /* depth test object behind */
        sceGumLoadIdentity();
        drawCube(0,0,-4,1.5f,1.5f,1.5f,0x0040ff40);
        /* 2D overlay */
        sceGuDisable(GU_DEPTH_TEST); sceGuDisable(GU_CULL_FACE);
        ScePspFMatrix4 ortho, id; gumOrtho(&ortho,0,SCR_W,SCR_H,0,-1,1);
        sceGumMatrixMode(GU_PROJECTION); sceGumLoadMatrix(&ortho);
        sceGumMatrixMode(GU_VIEW); gumLoadIdentity(&id); sceGumLoadMatrix(&id);
        sceGumMatrixMode(GU_MODEL); sceGumLoadIdentity();
        drawCube(60,40,0,20,10,0.01f,0x00ffffff);
        drawCube(420,20,0,28,28,0.01f,0x00202030);
        sceGuEnable(GU_DEPTH_TEST); sceGuEnable(GU_CULL_FACE);
        /* text */
        pspDebugScreenInit();
        pspDebugScreenSetXY(0,0); pspDebugScreenPuts("RENDER TEST MODE");
        pspDebugScreenSetXY(0,1); pspDebugScreenPuts("3D: cube  2D: rect  Depth: 2 cubes  Overlay: minimap");
        sceGuFinish(); sceGuSync(0,0); sceDisplayWaitVblankStart(); sceGuSwapBuffers();
        return;
    }
    sceGuClearColor(0x00203050);
    sceGuClearDepth(0);
    sceGuClear(GU_COLOR_BUFFER_BIT|GU_DEPTH_BUFFER_BIT);

    float px,py,pz,yaw;
    if(P.in_car){ px=C.x; py=1.2f; pz=C.z; yaw=C.yaw; }
    else { px=P.x; py=1.2f; pz=P.z; yaw=P.yaw; }
    float tex = px - sinf(yaw)*9;
    float tey = py+6;
    float tez = pz - cosf(yaw)*9;
    camX = lerpf(camX, tex, 0.08f);
    camY = lerpf(camY, tey, 0.08f);
    camZ = lerpf(camZ, tez, 0.08f);
    camYaw = lerpf(camYaw, yaw, 0.1f);
    ScePspFVector3 eye = { camX, camY, camZ };
    ScePspFVector3 center = { px, py, pz };
    ScePspFVector3 up = {0,1,0};
    ScePspFMatrix4 view, proj;
    gumLookAt(&view, &eye, &center, &up);
    gumPerspective(&proj, 75.0f, 480.0f/272.0f, 1.0f, 600.0f);
    sceGumMatrixMode(GU_PROJECTION); sceGumLoadMatrix(&proj);
    sceGumMatrixMode(GU_VIEW); sceGumLoadMatrix(&view);
    sceGumMatrixMode(GU_MODEL); sceGumLoadIdentity();

    /* ground */
    drawCube(0,-1,0, 220,0.4f,220, 0x00387038);
    /* roads: grid strips */
    int i,j;
    for(i=-4;i<=4;i++){
        drawCube(0,0.05f,i*25.0f, 220,0.05f,3, 0x00303030);
        drawCube(i*25.0f,0.05f,0, 3,0.05f,220, 0x00303030);
        /* center markings */
        for(j=-8;j<=8;j++) drawCube(j*25.0f,0.07f,i*25.0f, 2,0.02f,0.15f, 0x00ffffc0);
    }
    /* sidewalks */
    for(i=-4;i<=4;i++){
        drawCube(0,0.15f,i*25.0f+4, 220,0.1f,0.8f, 0x00707070);
        drawCube(0,0.15f,i*25.0f-4, 220,0.1f,0.8f, 0x00707070);
    }
    /* buildings */
    for(i=-4;i<=4;i++) for(j=-4;j<=4;j++){
        if(i==0 && j==0) continue;
        float h = 5 + ((i*7+j*13)%6)*4;
        drawCube(i*25.0f, h/2, j*25.0f, 6, h/2, 6, 0x00888898);
        /* windows band */
        drawCube(i*25.0f, h*0.6f, j*25.0f+6.1f, 5, 0.3f, 0.1f, 0x00a0c0ff);
    }
    /* streetlights */
    for(i=-4;i<=4;i++) for(j=-4;j<=4;j++){
        if((i+j)%2) continue;
        float x=i*25.0f+10, z=j*25.0f+10;
        drawCube(x, 4, z, 0.2f,4,0.2f, 0x00606060);
        drawCube(x, 8.2f, z, 0.8f,0.3f,0.8f, 0x00ffffc0);
    }
    /* car body + wheels */
    drawCube(C.x, 1, C.z, 2,0.8f,3.5f, 0x002040c0);
    drawCube(C.x-2.1f,0.6f,C.z-2.5f,0.5f,0.5f,0.5f,0x00101010);
    drawCube(C.x+2.1f,0.6f,C.z-2.5f,0.5f,0.5f,0.5f,0x00101010);
    drawCube(C.x-2.1f,0.6f,C.z+2.5f,0.5f,0.5f,0.5f,0x00101010);
    drawCube(C.x+2.1f,0.6f,C.z+2.5f,0.5f,0.5f,0.5f,0x00101010);
    /* player */
    if(!P.in_car){
        drawCube(P.x,1.0f,P.z,0.4f,0.9f,0.4f,0x00c0a040);
        drawCube(P.x,2.1f,P.z,0.35f,0.35f,0.35f,0x00f0d0a0);
    }

    /* minimap (2D overlay) */
    {
        ScePspFMatrix4 ortho, id;
        sceGuDisable(GU_DEPTH_TEST);
        sceGuDisable(GU_CULL_FACE);
        gumOrtho(&ortho, 0, SCR_W, SCR_H, 0, -1, 1);
        sceGumMatrixMode(GU_PROJECTION); sceGumLoadMatrix(&ortho);
        sceGumMatrixMode(GU_VIEW); gumLoadIdentity(&id); sceGumLoadMatrix(&id);
        sceGumMatrixMode(GU_MODEL); sceGumLoadIdentity();
        /* map background quad approximated */
        drawCube(420, 20, 0, 28, 28, 0.01f, 0x00202030);
        /* re-enable */
        sceGuEnable(GU_DEPTH_TEST);
        sceGuEnable(GU_CULL_FACE);
    }
    sceGuFinish();
    sceGuSync(0,0);
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();

    /* HUD via debug screen on top? Use pspDebugScreen for text overlay */
    pspDebugScreenInit();
    pspDebugScreenSetXY(0,0);
    pspDebugScreenSetTextColor(0xFFFFFFFF);
    char buf[64];
    if(missionProgress>=3) sprintf(buf,"MISSION COMPLETE! +$500  MONEY:$%d  %s", money, P.in_car?"DRIVING":"ON FOOT");
    else sprintf(buf,"OBJ: Collect 3 checkpoints (%d/3)  MONEY:$%d  %s", missionProgress, money, P.in_car?"DRIVING":"ON FOOT");
    pspDebugScreenPuts(buf);
    pspDebugScreenSetXY(0,1);
    sprintf(buf,"X=enter/exit car  Dpad=move/steer");
    pspDebugScreenPuts(buf);
    /* minimap */
    int mx=420, my=20;
    pspDebugScreenSetXY(mx/7, my/8);
    pspDebugScreenPuts("MAP");
    if(paused){
        pspDebugScreenSetXY(28,14); pspDebugScreenPuts("PAUSED");
        pspDebugScreenSetXY(28,16); pspDebugScreenPuts(pause_sel==0?"> Resume":"  Resume");
        pspDebugScreenSetXY(28,17); pspDebugScreenPuts(pause_sel==1?"> Quit":"  Quit");
    }
    if(settingsMode){
        int k;
        pspDebugScreenSetXY(10,4); pspDebugScreenPuts("CONTROLS (Select to close)");
        for(k=0;k<NACT;k++){
            pspDebugScreenSetXY(10,6+k);
            char buf[64]; sprintf(buf,"%s  [%s]%s", actName[k], remapping==k?"Press button...":"btn", settingsSel==k?" <":"");
            pspDebugScreenPuts(buf);
        }
        pspDebugScreenSetXY(10,6+NACT); pspDebugScreenPuts(settingsSel==NACT?"> Restore Defaults":"  Restore Defaults");
    }
}

int main(int argc,char** argv){
    (void)argc;(void)argv;
    setup_cb();
    initGU();
    pspDebugScreenInit();
    pspDebugScreenSetTextColor(0xFFFFFFFF);
    pspDebugScreenClear();
    pspDebugScreenPrintf("AFTERHOURS BOOT OK\n");
    { FILE*f=fopen("ms0:/PSP/GAME/AFTERHOURS/controls.cfg","r");
      if(f){ int k,v; for(k=0;k<NACT;k++) if(fscanf(f,"%u",&v)==1 && v!=0) actBtn[k]=v; fclose(f); } }
    while(running){
        update();
        render();
    }
    sceKernelExitGame();
    return 0;
}