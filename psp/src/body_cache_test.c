#include "collision.h"
#include "metro_body_cache.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

bool BodyCache_reference(Runner*, Instance*, Instance*, InstanceBBox, InstanceBBox);
static DataWin data;
static Runner runner;
static Sprite sprites[3];
static Instance body, obstacle;
static uint8_t pixels_a[2][8], pixels_b[8];
static uint8_t* masks_a[2] = {pixels_a[0],pixels_a[1]};
static uint8_t* masks_b[1] = {pixels_b};
static unsigned queries;

static void setup(void) {
    memset(&data,0,sizeof(data)); memset(&runner,0,sizeof(runner));
    memset(&body,0,sizeof(body)); memset(&obstacle,0,sizeof(obstacle));
    memset(sprites,0,sizeof(sprites));
    memset(pixels_a,0x80,sizeof(pixels_a)); memset(pixels_b,0x80,sizeof(pixels_b));
    sprites[0]=(Sprite){.present=true,.width=8,.height=8,.marginRight=7,.marginBottom=7,
        .sepMasks=1,.maskCount=2,.masks=masks_a,.maskWidth=8,.maskHeight=8};
    sprites[1]=sprites[0]; sprites[1].maskCount=1; sprites[1].masks=masks_b;
    sprites[2]=sprites[0];
    data.sprt.count=3; data.sprt.sprites=sprites; runner.dataWin=&data;
    body=(Instance){.instanceId=100001,.objectIndex=0,.active=true,.maskIndex=-1,.spriteIndex=0,
        .x=16,.y=16,.xprevious=16,.yprevious=16,.imageXscale=1,.imageYscale=1,.pathIndex=-1};
    obstacle=body; obstacle.instanceId=100002; obstacle.objectIndex=2; obstacle.spriteIndex=1;
    obstacle.solid=true;
    MetroBodyCache_init(0,1,true,false);
}

static bool query(void) {
    InstanceBBox a=Collision_computeBBox(&runner,&body), b=Collision_computeBBox(&runner,&obstacle);
    bool expected=BodyCache_reference(&runner,&body,&obstacle,a,b);
    bool actual=Collision_instancesOverlapPrecise(&runner,&body,&obstacle,a,b);
    assert(actual==expected);
    queries++;
    return actual;
}

static bool call_place_free(VMContext* vm,BuiltinFunc function) {
    CallFrame frame={.self=&body};
    vm->currentCallFrame=&frame;
    RValue args[]={RValue_makeReal(body.x),RValue_makeReal(body.y)};
    RValue answer=function(vm,args,2);
    vm->currentCallFrame=NULL;
    return RValue_toBool(answer);
}

static void outer_query(void) {
    setup(); data.gen8.wadVersion=16;
    VMContext* vm=VM_create(&data); assert(vm); vm->runner=&runner;
    BuiltinFunc place_free=VM_findBuiltin(vm,"place_free"); assert(place_free);
    arrput(runner.instances,&body); arrput(runner.instances,&obstacle);
    obstacle.solid=false; assert(call_place_free(vm,place_free));
    obstacle.solid=true; assert(!call_place_free(vm,place_free)); assert(!call_place_free(vm,place_free));
    obstacle.solid=false; assert(call_place_free(vm,place_free));
    obstacle.solid=true; memset(pixels_b,0x01,8);
    assert(call_place_free(vm,place_free)); assert(call_place_free(vm,place_free));
    Instance added=obstacle; added.instanceId=100003; added.spriteIndex=2;
    arrput(runner.instances,&added);
    assert(!call_place_free(vm,place_free));
    added.active=false; assert(call_place_free(vm,place_free));
    added.active=true; added.x=40; assert(call_place_free(vm,place_free));
    added.x=16; assert(!call_place_free(vm,place_free));
    assert(MetroBodyCache_stats().reused>0);
    arrfree(runner.instances); runner.instances=NULL;
    vm->runner=NULL; VM_free(vm);
    puts("Real place_free builtin: opening/closing solid, introducing/removing/moving blocker passed");
}

static int find_name(const DataWin* source, const char* name, bool sprite) {
    unsigned count=sprite ? source->sprt.count : source->objt.count;
    for (unsigned i=0;i<count;i++) {
        const char* candidate=sprite ? source->sprt.sprites[i].name : source->objt.objects[i].name;
        if (candidate && !strcmp(candidate,name)) return (int)i;
    }
    return -1;
}

static void real_masks(const char* path) {
    DataWinParserOptions options={.parseGen8=true,.parseSprt=true,.parseObjt=true,.parseStrg=true};
    DataWin* source=DataWin_parse(path,options); assert(source);
    int dead=find_name(source,"objDeadBody",false), player_dead=find_name(source,"objPlayerDead",false);
    int locker=find_name(source,"objLockerH",false), sprite=find_name(source,"sprEBackBlunt",true);
    assert(dead>=0 && player_dead>=0 && locker>=0 && sprite>=0);
    setup(); runner.dataWin=source;
    body.objectIndex=dead; body.spriteIndex=sprite;
    obstacle.objectIndex=locker; obstacle.spriteIndex=source->objt.objects[locker].spriteId;
    obstacle.maskIndex=source->objt.objects[locker].textureMaskId;
    obstacle.x=300; obstacle.y=200;
    MetroBodyCache_init(dead,player_dead,true,false);
    unsigned before=queries;
    for (unsigned i=0;i<600;i++) {
        body.x=body.xprevious=280+(float)(i%30)*0.5f;
        body.y=body.yprevious=180+(float)((i/30)%20)*0.5f;
        body.imageAngle=(i%9)*22.5; body.imageIndex=(float)(i%source->sprt.sprites[sprite].maskCount);
        body.imageXscale=(i&1) ? 1.0f : -1.0f;
        runner.collisionCompatibilityMode=(i&2)!=0;
        query(); query();
    }
    assert(MetroBodyCache_stats().reused>0 && MetroBodyCache_stats().errors_total==0);
    printf("Original Metro masks: %u differential queries passed\n",queries-before);
    MetroBodyCache_init(-1,-1,false,false); DataWin_free(source);
}

int main(int argc,char** argv) {
    setup(); assert(query()); assert(query());
    assert(MetroBodyCache_stats().reused==1 && "stationary exact pair must reuse its result");
    // Both true and false results must be reusable; mutate bytes without changing pointers.
    memset(pixels_b,0x01,sizeof(pixels_b)); assert(!query()); assert(!query());
    assert(MetroBodyCache_stats().mask_changes>0);
    memset(pixels_b,0x80,sizeof(pixels_b)); assert(query()); assert(query());
    assert(MetroBodyCache_stats().reused==3);
    // A new animation frame changes the selected mask, and an in-place edit changes it again.
    memset(pixels_a[1],0x01,8); body.imageIndex=1; assert(!query()); assert(!query());
    memset(pixels_a[1],0x80,8); assert(query());
    body.imageIndex=0;
    obstacle.x=17; assert(!query()); assert(!query()); obstacle.x=16; assert(query());
    // All pose, compatibility and sprite-bound changes are checked against the oracle.
    const float scales[]={1,-1,0.5f,1.25f};
    const double angles[]={0,15,90,180,270};
    for (unsigned i=0;i<240;i++) {
        body.x=body.xprevious=16+(float)(i%5)*0.25f;
        body.y=body.yprevious=16+(float)((i/5)%5)*0.25f;
        body.imageAngle=angles[i%5]; body.imageXscale=scales[(i/5)%4];
        obstacle.imageAngle=angles[(i/3)%5]; obstacle.imageYscale=scales[(i/7)%4];
        runner.collisionCompatibilityMode=(i&1)!=0;
        query(); query();
    }
    // Source masks are mutable; never rely only on pointer identity or a hash collision.
    setup(); query(); pixels_b[0]^=0x80; query(); query();
    sprites[0].originX=1; query(); query(); sprites[0].marginLeft=1; query();
    sprites[0].maskOffsetX=1; query(); sprites[0].maskWidth=7; query();
    body.maskIndex=2; query(); body.maskIndex=-1;
    // Moving or not-yet-settled bodies and other object kinds must use the original walk.
    setup(); query(); unsigned reused=MetroBodyCache_stats().reused;
    body.speed=1; query(); query(); assert(MetroBodyCache_stats().reused==reused);
    body.speed=0; body.hspeed=1; query(); body.hspeed=0; body.xprevious=15; query();
    body.xprevious=16; body.vspeed=1; query(); body.vspeed=0;
    body.physicsBody=(struct PhysicsBody*)(uintptr_t)1; query(); body.physicsBody=NULL;
    body.xprevious=16; body.objectIndex=2; query();
    assert(MetroBodyCache_stats().moving>=4 && MetroBodyCache_stats().other_kind>0);
    // New/removed solids are still evaluated by the caller, never by a cached global answer.
    setup(); obstacle.solid=false;
    assert(!obstacle.solid || !query());
    obstacle.solid=true; assert(query());
    obstacle.solid=false; assert(!obstacle.solid || !query());
    obstacle.solid=true; obstacle.x=40; assert(!query()); obstacle.x=16; assert(query());
    // A newly introduced different obstacle must not reuse the previous pair's false result.
    setup(); memset(pixels_b,0x01,8); assert(!query());
    obstacle.instanceId=100003; obstacle.spriteIndex=2; assert(query());
    // Oversized mask data must not be copied into the bounded entry.
    setup(); static uint8_t large[1025]; uint8_t* large_masks[]={large};
    sprites[1].masks=large_masks; sprites[1].maskWidth=8193; sprites[1].maskHeight=1;
    memset(large,0xff,sizeof(large)); query(); query(); assert(MetroBodyCache_stats().oversized>0);
    // Reset/reused IDs and eviction cannot retain a different geometric result.
    setup(); query(); MetroBodyCache_clear(); unsigned misses=MetroBodyCache_stats().misses;
    query(); assert(MetroBodyCache_stats().misses>misses);
    // A reset also invalidates a still-pending store token.
    MetroBodyCache_clear(); MetroBodyCacheTicket pending; bool answer;
    InstanceBBox box_a=Collision_computeBBox(&runner,&body), box_b=Collision_computeBBox(&runner,&obstacle);
    assert(!MetroBodyCache_lookup(&runner,&body,&obstacle,&sprites[0],&sprites[1],box_a,box_b,&pending,&answer));
    MetroBodyCache_clear(); MetroBodyCache_record(&pending,false,1);
    misses=MetroBodyCache_stats().misses; assert(query()); assert(MetroBodyCache_stats().misses>misses);
    for (unsigned i=0;i<256;i++) { obstacle.instanceId=200000+i; query(); }
    assert(MetroBodyCache_stats().evictions>0);
    // Verify-on-hit recomputes the original path and must report zero mismatches.
    setup(); MetroBodyCache_init(0,1,true,true); query(); query(); query();
    assert(MetroBodyCache_stats().verified==2 && MetroBodyCache_stats().reused==0);
    assert(MetroBodyCache_stats().errors_total==0);
    // Disabled is an explicit instrument state, not a successful cache hit.
    MetroBodyCache_init(0,1,false,false); query(); query();
    assert(MetroBodyCache_stats().disabled>0 && MetroBodyCache_stats().hits==0);
    outer_query();
    if (argc==2) real_masks(argv[1]);
    printf("Body cache: %u differential queries passed; true/false reuse, mutation, pose, doors, moving bodies, eviction, reset and verify mode\n",queries);
    return 0;
}
