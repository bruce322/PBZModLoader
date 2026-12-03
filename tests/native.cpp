// Exercise the actual machine-code generators in an isolated native process.
#include "../src/core.hpp"
#include "../src/mod-validation.hpp"
#include <thread>
#include <cassert>
struct FString { const wchar_t* data; int count; int capacity; };
void* expectedContext; void* expectedArgv;
void capture(void* context,const FString* name,void* argv) {
    assert(context==expectedContext && argv==expectedArgv);
    assert(std::wstring(name->data)==L"PBZModLoader/bootstrap");
    assert(name->count==22 && name->capacity==22);
}
void testImageFallback() {
    SYSTEM_INFO info{}; GetSystemInfo(&info);
    const size_t page=info.dwPageSize;
    auto base=(unsigned char*)VirtualAlloc(nullptr,8*page,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    assert(base);
    auto dos=(IMAGE_DOS_HEADER*)base;
    dos->e_magic=IMAGE_DOS_SIGNATURE; dos->e_lfanew=0x80;
    auto nt=(IMAGE_NT_HEADERS64*)(base+dos->e_lfanew);
    nt->Signature=IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine=IMAGE_FILE_MACHINE_AMD64;
    nt->FileHeader.SizeOfOptionalHeader=sizeof(IMAGE_OPTIONAL_HEADER64);
    nt->OptionalHeader.Magic=IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt->OptionalHeader.SectionAlignment=DWORD(page);
    nt->OptionalHeader.SizeOfImage=DWORD(7*page+16);
    nt->FileHeader.NumberOfSections=1;
    nt->OptionalHeader.SizeOfHeaders=dos->e_lfanew+sizeof(*nt);
    std::memset(nt+1,0xff,sizeof(IMAGE_SECTION_HEADER));
    for(size_t i=1;i<8;++i) std::memcpy(base+i*page,"probe",5);
    auto protectPage=[&](size_t i,DWORD flags) { DWORD old; assert(VirtualProtect(base+i*page,page,flags,&old)); };
    protectPage(1,PAGE_EXECUTE_READ);
    protectPage(2,PAGE_NOACCESS);
    protectPage(3,PAGE_READONLY);
    protectPage(4,PAGE_READWRITE|PAGE_GUARD);
    assert(VirtualFree(base+5*page,page,MEM_DECOMMIT));
    protectPage(6,PAGE_EXECUTE);
    protectPage(7,PAGE_EXECUTE_READ);
    const auto process=GetCurrentProcess();
    auto image=snapshotImage(process,(U64)(UINT_PTR)base);
    assert(image.bytes.empty() && image.sections.size()==4);
    assert(image.contains(0,page,IMAGE_SCN_MEM_WRITE));
    assert(image.contains(3*page,5) && !image.contains(3*page,5,IMAGE_SCN_MEM_WRITE));
    assert(image.ascii(3*page)=="probe");
    for(size_t i:{2,4,5,6}) assert(!image.contains(i*page,1));
    assert(!image.contains(2*page-1,2) && !image.contains(8*page-1,2));
    assert((image.find({'p','r','o','b','e'})==std::vector<size_t>{page,7*page}));
    MEMORY_BASIC_INFORMATION region{};
    assert(VirtualQuery(base+4*page,&region,sizeof(region)) && (region.Protect&PAGE_GUARD));
    region.Protect=PAGE_WRITECOPY;
    assert(imageFlags(region)==(IMAGE_SCN_MEM_READ|IMAGE_SCN_MEM_WRITE));
    region.Protect=PAGE_EXECUTE_WRITECOPY;
    assert(imageFlags(region)==(IMAGE_SCN_MEM_READ|IMAGE_SCN_MEM_WRITE|IMAGE_SCN_MEM_EXECUTE));
    nt->FileHeader.NumberOfSections=0;
    assert(snapshotImage(process,(U64)(UINT_PTR)base).sections.size()==4);
    nt->OptionalHeader.SizeOfImage=1;
    assert(validImageEntry((U64)(UINT_PTR)base,page,14));
    for(size_t offset:{size_t(0),2*page-1,3*page,4*page,5*page,6*page,8*page,MaxImageBytes})
        assert(!validImageEntry((U64)(UINT_PTR)base,offset,14));
    auto fallback=[&](DWORD declared,const char* reason) {
        nt->OptionalHeader.SizeOfImage=declared;
        auto issue=imageSizeIssue((U64)(UINT_PTR)base,readImageSize((U64)(UINT_PTR)base));
        assert(issue && std::string(issue)==reason);
        auto recovered=snapshotImage(process,(U64)(UINT_PTR)base);
        assert(recovered.bytes.empty() && recovered.sections.size()==4 && recovered.contains(8*page-1,1,IMAGE_SCN_MEM_EXECUTE));
        assert(!recovered.contains(8*page,1));
        assert((recovered.find({'p','r','o','b','e'})==std::vector<size_t>{page,7*page}));
        for(size_t i:{2,4,5,6}) assert(!recovered.contains(i*page,1));
    };
    fallback(0,"zero");
    fallback(1,"smaller than PE headers");
    fallback(DWORD(MaxImageBytes+1),"exceeds 1 GiB limit");
    fallback(DWORD(8*page-1),"not aligned to SectionAlignment");
    fallback(DWORD(9*page),"extends beyond module allocation");
    fallback(DWORD(7*page),"ends before module allocation");
    nt->OptionalHeader.SizeOfImage=DWORD(8*page);
    assert(!imageSizeIssue((U64)(UINT_PTR)base,readImageSize((U64)(UINT_PTR)base)));
    assert(snapshotImage(process,(U64)(UINT_PTR)base).sections.size()==4);
    nt->OptionalHeader.AddressOfEntryPoint=DWORD(page);
    DWORD entryRva=0;
    assert(readImageEntryPoint((U64)(UINT_PTR)base,entryRva) && entryRva==page);
    nt->Signature=0;
    assert(!readImageEntryPoint((U64)(UINT_PTR)base,entryRva));
    nt->Signature=IMAGE_NT_SIGNATURE;
    dos->e_lfanew=LONG(2*page);
    assert(!readImageEntryPoint((U64)(UINT_PTR)base,entryRva));
    dos->e_lfanew=0x80;
    auto reject=[&] { try { snapshotImage(process,(U64)(UINT_PTR)base); } catch(const std::runtime_error&) { return; } assert(false); };
    nt->Signature=0; reject(); nt->Signature=IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine=IMAGE_FILE_MACHINE_I386; reject(); nt->FileHeader.Machine=IMAGE_FILE_MACHINE_AMD64;
    dos->e_lfanew=LONG(2*page); reject(); dos->e_lfanew=0x80;
    assert(VirtualFree(base,0,MEM_RELEASE));
    auto huge=VirtualAlloc(nullptr,MaxImageBytes+page,MEM_RESERVE,PAGE_NOACCESS); assert(huge);
    bool refused=false;
    try { imageAllocationSize((U64)(UINT_PTR)huge); } catch(const std::runtime_error&) { refused=true; }
    assert(refused && VirtualFree(huge,0,MEM_RELEASE));
    std::cout<<"PASS image fallback: VirtualQuery bounds, malformed headers and oversized allocations\n";
}
int main() {
    testImageFallback();
    HANDLE process=GetCurrentProcess();
    {
        assert(number(L"0",1)==0 && number(L"1",1)==1);
        const wchar_t* invalid[]={L"",L"-1",L"2",L"abc",L"999999999999999999999"};
        for(const auto value:invalid) {
            bool rejected=false;
            try { number(value,1); } catch(const std::runtime_error&) { rejected=true; }
            assert(rejected);
        }
        std::cout<<"PASS numeric config parsing rejects malformed and out-of-range values\n";
    }
    {
        const auto testRoot=fs::temp_directory_path()/("pbz-config-test-"+std::to_string(GetCurrentProcessId()));
        std::error_code ignored; fs::remove_all(testRoot,ignored);
        fs::create_directories(testRoot/L"mods/A"); fs::create_directories(testRoot/L"mods/B");
        {
            std::ofstream f(testRoot/L"mods.ini",std::ios::binary);
            f<<"[Loader]\r\nVersion=1\r\n[Mods]\r\nA=0\r\n";
        }
        { std::ofstream f(testRoot/L"mods/A/main.js",std::ios::binary); f<<"// A"; }
        { std::ofstream f(testRoot/L"mods/B/main.js",std::ios::binary); f<<"// B"; }
        std::vector<ModInfo> found;
        const auto text=config(testRoot,"./mods/",&found);
        assert(found.size()==2);
        assert(text.find(R"("id":"A")")!=std::string::npos && text.find(R"("id":"B")")!=std::string::npos);
        assert(text.find(R"("enabled":false)")!=std::string::npos);
        { std::ofstream f(testRoot/L"mods.ini",std::ios::binary); f<<"[Loader]\r\n"; }
        bool rejected=false;
        try { config(testRoot,"./mods/"); } catch(const std::runtime_error&) { rejected=true; }
        assert(rejected);
        { std::ofstream f(testRoot/L"mods.ini",std::ios::binary); f<<"[Loader]\r\nVersion=1\r\n[Mods]\r\nA=2\r\n"; }
        rejected=false;
        try { config(testRoot,"./mods/"); } catch(const std::runtime_error& e) {
            rejected=std::string(e.what()).find("Config number out of range")!=std::string::npos;
        }
        assert(rejected);
        fs::remove_all(testRoot,ignored);
        std::cout<<"PASS runtime config discovery and validation\n";
    }
    {
        auto image=snapshotImage(process,(U64)(UINT_PTR)GetModuleHandleW(nullptr));
        assert(image.bytes.empty());
        assert(!image.sections.empty());
        bool executable=false;
        for(auto s:image.sections) if(s.flags&IMAGE_SCN_MEM_EXECUTE) {
            assert(image.contains(s.begin,1,IMAGE_SCN_MEM_READ));
            (void)image.value<unsigned char>(s.begin);
            executable=true; break;
        }
        assert(executable);
        std::cout<<"PASS mapped image view: no payload copy, executable section readable\n";
    }
    {
        auto memory=(unsigned char*)VirtualAlloc(nullptr,8192,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE); assert(memory);
        memory[0x100]=0x48; memory[0x101]=0x8b; memory[0x102]=0x01;
        ImageView view{memory,(U64)(UINT_PTR)memory,{{0x100,3,IMAGE_SCN_MEM_READ|IMAGE_SCN_MEM_EXECUTE}}};
        assert(view.bytes.empty());
        assert(view.find({0x48,0x8b,0x01})==std::vector<size_t>{0x100});
        assert(view.value<unsigned char>(0x101)==0x8b);
        VirtualFree(memory,0,MEM_RELEASE);
        std::cout<<"PASS mapped image view: borrowed bytes scan correctly\n";
    }
    {
        auto guard=VirtualAlloc(nullptr,4096,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE); assert(guard);
        DWORD old=0; assert(VirtualProtect(guard,4096,PAGE_NOACCESS,&old));
        assert(!mappedReadable((U64)(UINT_PTR)guard,1));
        VirtualFree(guard,0,MEM_RELEASE);
        std::cout<<"PASS mapped image view: inaccessible pages rejected\n";
    }
    {
        auto executeOnly=VirtualAlloc(nullptr,4096,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE); assert(executeOnly);
        DWORD old=0; assert(VirtualProtect(executeOnly,4096,PAGE_EXECUTE,&old));
        assert(!mappedReadable((U64)(UINT_PTR)executeOnly,1));
        VirtualFree(executeOnly,0,MEM_RELEASE);
        std::cout<<"PASS mapped image view: execute-only pages rejected\n";
    }
    {
        auto fake=(unsigned char*)VirtualAlloc(nullptr,0x10000,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE); assert(fake);
        std::memset(fake,0x90,0x10000);
        const unsigned char start[]={0x48,0x8b,0x09,0x48,0x8b,0x01,0x48,0xff,0x20};
        std::memcpy(fake+0x1100,start,sizeof(start));
        ImageView view{fake,(U64)(UINT_PTR)fake,{{0x1000,0x500,IMAGE_SCN_MEM_READ|IMAGE_SCN_MEM_EXECUTE}}};
        HookSites sites{}; sites.call=0x1000; sites.start=0x1100; sites.loggers={0x1200,0x1300,0x1400}; sites.loggerHooks=true;
        auto installed=install(process,(U64)(UINT_PTR)fake,view,sites);
        assert(fake[0x1000]==0xe8);
        assert(fake[0x1200]==0xe9 && fake[0x1300]==0xe9 && fake[0x1400]==0xe9);
        assert(fake[0x1100]==0x48); // start thunk itself is not patched
        VirtualFree((void*)installed.slab,0,MEM_RELEASE);
        VirtualFree(fake,0,MEM_RELEASE);
        std::cout<<"PASS mapped image view: install reads borrowed bytes\n";
    }
    {
        auto fake=(unsigned char*)VirtualAlloc(nullptr,0x10000,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE); assert(fake);
        std::memset(fake,0x90,0x10000);
        const unsigned char start[]={0x48,0x8b,0x09,0x48,0x8b,0x01,0x48,0xff,0x20};
        std::memcpy(fake+0x1100,start,sizeof(start));
        ImageView view{fake,(U64)(UINT_PTR)fake,{{0x1000,0x500,IMAGE_SCN_MEM_READ|IMAGE_SCN_MEM_EXECUTE}}};
        HookSites sites{}; sites.call=0x1000; sites.start=0x1100; sites.loggers={0x1200,0x1300,0x1400}; sites.loggerHooks=false;
        auto installed=install(process,(U64)(UINT_PTR)fake,view,sites);
        assert(fake[0x1000]==0xe8);
        assert(fake[0x1200]==0x90 && fake[0x1300]==0x90 && fake[0x1400]==0x90);
        VirtualFree((void*)installed.slab,0,MEM_RELEASE);
        VirtualFree(fake,0,MEM_RELEASE);
        std::cout<<"PASS logger hooks optional: no logger signatures required or patched\n";
    }
    {
        auto two=(unsigned char*)VirtualAlloc(nullptr,8192,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE); assert(two);
        DWORD old; assert(VirtualProtect(two,4096,PAGE_EXECUTE_READ,&old));
        Bytes cross={0x90,0x91,0x92,0x93,0x94}; patch(process,(U64)(two+4094),cross);
        assert(two[4094]==0x90 && two[4095]==0x91 && two[4096]==0x92 && two[4097]==0x93 && two[4098]==0x94);
        MEMORY_BASIC_INFORMATION first{},second{};
        assert(VirtualQuery(two,&first,sizeof(first))==sizeof(first));
        assert(VirtualQuery(two+4096,&second,sizeof(second))==sizeof(second));
        assert(first.Protect==PAGE_EXECUTE_READ);
        assert(second.Protect==PAGE_READWRITE);
    }
    auto slab=(U64)VirtualAlloc(nullptr,SLAB_SIZE,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE); assert(slab);
    auto start=startStub(slab,(U64)&capture); write(process,slab,start.data(),start.size());
    const wchar_t text[]=L"PBZModLoader/bootstrap";
    FString name={(wchar_t*)(slab+4160),22,22}; write(process,slab+4128,&name,sizeof(name)); write(process,slab+4160,text,sizeof(text));
    U64 original=slab+2048, operand=slab+4208;
    Bytes stolen={0x80,0x3d}; rel32(stolen,original+7,operand); stolen.push_back(5);
    // Original cmp followed by setae al; ret. The relocated cmp must preserve flags.
    Bytes fake=stolen; fake.insert(fake.end(),{0x0f,0x93,0xc0,0xc3}); write(process,original,fake.data(),fake.size());
    *(unsigned char*)operand=5;
    auto logger=loggerStub(slab+256,slab+4096,original,stolen,false,(U64)&pbzCaptureLog); write(process,slab+256,logger.data(),logger.size());
    auto diagnostics=loggerStub(slab+768,slab+4096,original,stolen,true,(U64)&pbzCaptureLog); write(process,slab+768,diagnostics.data(),diagnostics.size());
    DWORD old; assert(VirtualProtect((void*)slab,4096,PAGE_EXECUTE_READ,&old)); FlushInstructionCache(process,(void*)slab,4096);
    expectedContext=(void*)0x1234; expectedArgv=(void*)0x5678;
    ((void(*)(void*,FString*,void*))slab)(expectedContext,nullptr,expectedArgv);
    assert(*(U64*)(slab+4104)==1);
    auto emit=(unsigned char(*)(void*,const FString*))(slab+256);
    const wchar_t message[]=L"[PBZMOD] native stub test"; FString msg={message,(int)std::size(message),(int)std::size(message)};
    assert(emit(nullptr,&msg)==1); assert(*(U64*)(slab+4096)==1);
    assert(*(U64*)(slab+8192)==1); assert(std::wstring((wchar_t*)(slab+8192+16),std::size(message)-1)==message);
    const wchar_t other[]=L"unrelated"; FString skip={other,10,10}; emit(nullptr,&skip); emit(nullptr,nullptr); assert(*(U64*)(slab+4096)==1);
    // Invalid pointers are rejected by the C++ guard, not dereferenced in the stub.
    emit(nullptr,(FString*)(UINT_PTR)1);
    FString badData{(wchar_t*)(UINT_PTR)1,20,20}; emit(nullptr,&badData);
    assert(*(U64*)(slab+4096)==1);
    std::wstring longMessage=L"[PBZMOD]"+std::wstring(3000,L'x'); FString longMsg={longMessage.c_str(),(int)longMessage.size()+1,(int)longMessage.size()+1}; emit(nullptr,&longMsg);
    assert(*(unsigned*)(slab+8192+2048+8)==1000);
    std::vector<std::thread> workers; for(int i=0;i<8;++i) workers.emplace_back([&]{for(int j=0;j<16;++j) assert(emit(nullptr,&msg)==1);});
    for(auto& t:workers)t.join(); assert(*(U64*)(slab+4096)==130);
    for(int i=0;i<130;++i) assert(*(U64*)(slab+8192+i*2048)==(U64)i+1);
    for(int i=0;i<300;++i) emit(nullptr,&msg);
    assert(*(U64*)(slab+4096)==430);
    for(U64 i=174;i<430;++i) assert(*(U64*)(slab+8192+(i%256)*2048)==i+1);
    auto emitDiagnostic=(unsigned char(*)(void*,const FString*))(slab+768);
    emitDiagnostic(nullptr,&skip);
    const wchar_t shortText[]=L"!"; FString shortMsg={shortText,2,2}; emitDiagnostic(nullptr,&shortMsg);
    emitDiagnostic(nullptr,nullptr);
    assert(*(U64*)(slab+4096)==432);
    assert(std::wstring((wchar_t*)(slab+8192+(430%256)*2048+16),9)==L"unrelated");
    assert(*(unsigned*)(slab+8192+(431%256)*2048+8)==1);
    VirtualFree((void*)slab,0,MEM_RELEASE);
    auto temp=fs::temp_directory_path()/(L"pbz-loader-test-"+std::to_wstring(GetCurrentProcessId()));
    std::error_code tempError; fs::remove_all(temp,tempError);
    assert(fs::create_directory(temp)); fs::create_directories(temp/L"mods/a");
    {
        auto root=temp/L"validation";
        fs::create_directories(root/L"generated-mods/test");
        const std::string code="module.exports = '\xe4\xb8\xad\xe6\x96\x87';";
        { std::ofstream f(root/L"generated-mods/test/main.js",std::ios::binary); f<<code; }
        auto string=[](const std::wstring& value) { return GameString{value.c_str(),(int)value.size()+1,(int)value.size()+1}; };
        std::wstring path=L"../../../ProjectPBZ/Content/JavaScript/PBZModLoader/generated-mods/test/main.js";
        auto name=string(path);
        GameBytes bytes{(const unsigned char*)code.data(),(int)code.size(),(int)code.size()};
        assert(trustedModBytes(root,&name,&bytes));
        std::wstring raw=L"module.exports = '\u4e2d\u6587';";
        auto source=string(raw); assert(trustedModText(root,&name,&source));
        std::wstring wrapped=L"(function (exports, require, module, __filename, __dirname) { "+raw+L"\n});";
        source=string(wrapped); assert(trustedModText(root,&name,&source));
        wrapped+=L"evil()"; source=string(wrapped); assert(!trustedModText(root,&name,&source));
        bytes.count--; assert(!trustedModBytes(root,&name,&bytes)); bytes.count++;
        for(const auto& denied:{L"project/mainstart.js",L"PBZModLoader/../MainStart.js",L"PBZModLoader/generated-mods/../manager.js",L"OtherPBZModLoader/generated-mods/test/main.js",L"PBZModLoader/generated-mods/test/main.js:stream"}) {
            std::wstring value=denied; auto rejected=string(value);
            assert(!trustedModBytes(root,&rejected,&bytes));
        }
        // A validator path may contain an unrelated PBZModLoader segment before the real tree.
        std::wstring prefixed=L"../../../PBZModLoader/ProjectPBZ/Content/JavaScript/PBZModLoader/generated-mods/test/main.js";
        auto prefixedPath=string(prefixed);
        assert(trustedModBytes(root,&prefixedPath,&bytes));
        assert(!trustedModBytes(root,nullptr,&bytes));
        source.count=0; assert(!trustedModText(root,&name,&source));
        std::cout<<"PASS MOD validation: exact bytes, UTF-8, CommonJS wrapper, game paths, traversal and content mismatch\n";
    }
    { std::ofstream f(temp/L"mods/a/main.js"); f<<"module.exports={};"; }
    auto iniTest=[&](const std::string& content,bool expected) {
        { std::ofstream f(temp/L"mods.ini"); f<<content; }
        // Invalidate Windows INI cache between fixture writes.
        WritePrivateProfileStringW(nullptr,nullptr,nullptr,(temp/L"mods.ini").c_str());
        bool accepted=false; try { config(temp,"./mods/"); accepted=true; } catch(const std::exception&) {}
        assert(accepted==expected);
    };
    const std::string automatic="[Loader]\nVersion=1\n";
    iniTest(automatic,true);
    assert(config(temp,"./mods/").find("\"id\":\"a\",\"enabled\":true")!=std::string::npos);
    iniTest("[Loader]\n",false);
    iniTest("[Loader]\nVersion=2\n",false);
    iniTest(automatic+"[Mods]\na=2\n",false);
    iniTest(automatic,true);
    fs::create_directories(temp/L"scripts/generated-mods/removed");
    { std::ofstream f(temp/L"scripts/generated-mods/removed/main.js"); f<<"stale"; }
    { std::ofstream f(temp/L"mods/a/helper.js"); f<<"module.exports=42;"; }
    { std::ofstream f(temp/L"scripts/manager.js"); f<<"keep"; }
    syncMods(temp,temp/L"scripts");
    assert(fs::is_regular_file(temp/L"scripts/generated-mods/a/main.js"));
    assert(fs::is_regular_file(temp/L"scripts/generated-mods/a/helper.js"));
    assert(!fs::exists(temp/L"scripts/generated-mods/removed"));
    assert(fs::is_regular_file(temp/L"scripts/manager.js"));
    assert(fs::is_regular_file(temp/L"mods/a/main.js"));
    fs::remove(temp/L"mods/a/helper.js");
    syncMods(temp,temp/L"scripts");
    assert(!fs::exists(temp/L"scripts/generated-mods/a/helper.js"));
    { std::ofstream f(temp/L"mods/tsonly/main.ts"); f<<"export const value: number = 1;"; }
    auto generated=config(temp,"./mods/");
    assert(generated.find("tsonly")==std::string::npos);
    fs::create_directories(temp/L"mods/z");
    fs::create_directories(temp/L"mods/helper/nested");
    { std::ofstream f(temp/L"mods/z/main.js"); f<<"module.exports={};"; }
    { std::ofstream f(temp/L"mods/helper/nested/main.js"); f<<"module.exports={};"; }
    { std::ofstream f(temp/L"mods/loose.js"); f<<"module.exports={};"; }
    generated=config(temp,"./mods/");
    assert(generated.find("\"entry\":\"./mods/a/main.js\"")!=std::string::npos);
    assert(generated.find("\"id\":\"a\"")<generated.find("\"id\":\"z\""));
    assert(generated.find("helper")==std::string::npos && generated.find("loose")==std::string::npos);
    iniTest(automatic+"[Mods]\na=0\nz=1\nabsent=0\n",true);
    assert(config(temp,"./mods/").find("\"id\":\"a\",\"enabled\":false")!=std::string::npos);
    fs::remove(temp/L"mods/z/main.js");
    assert(config(temp,"./mods/").find("\"id\":\"z\"")==std::string::npos);
    {
        std::ofstream f(temp/L"mods.ini",std::ios::binary);
        const char bom[]="\xEF\xBB\xBF" "[Loader]\nVersion=1\n";
        f.write(bom,sizeof(bom)-1); f.close();
        WritePrivateProfileStringW(nullptr,nullptr,nullptr,(temp/L"mods.ini").c_str());
        bool rejected=false; try { config(temp,"./mods/"); } catch(const std::exception&) { rejected=true; }
        assert(rejected);
        std::cout<<"PASS config rejects UTF-8 BOM\n";
    }
    std::cout<<"PASS config: versioned auto discovery, switches, BOM rejection, TypeScript-only directories ignored\n";
    iniTest(automatic,true);
    { std::ofstream f(temp/L"mods/a/main.js"); f<<"module.exports={};"; }
    { std::ofstream f(temp/L"mods/a/helper.js"); f<<"module.exports=42;"; }
    syncMods(temp,temp/L"scripts");
    resetReloads(temp/L"scripts");
    assert(!fs::exists(temp/L"scripts/generated-reloads/1"));
    publishReload(temp,temp/L"scripts",1);
    assert(fs::exists(temp/L"scripts/generated-reloads/1/config.js"));
    { std::ifstream f(temp/L"scripts/generated-reloads/1/config.js"); std::ostringstream content; content<<f.rdbuf();
      assert(content.str().find("./generated-reloads/1/generated-mods/a/main.js")!=std::string::npos); }
    auto first=sha256(temp/L"scripts/generated-reloads/1/generated-mods/a/helper.js");
    { std::ofstream f(temp/L"mods/a/helper.js"); f<<"module.exports=43;"; }
    publishReload(temp,temp/L"scripts",2);
    assert(fs::exists(temp/L"scripts/generated-reloads/2/config.js"));
    assert(first==sha256(temp/L"scripts/generated-reloads/1/generated-mods/a/helper.js"));
    assert(first!=sha256(temp/L"scripts/generated-reloads/2/generated-mods/a/helper.js"));
    fs::rename(temp/L"mods.ini",temp/L"mods.ini.bak");
    bool rejected=false; try { publishReload(temp,temp/L"scripts",3); } catch(const std::exception&) { rejected=true; }
    assert(rejected && !fs::exists(temp/L"scripts/generated-reloads/3"));
    fs::rename(temp/L"mods.ini.bak",temp/L"mods.ini");
    publishReloadFailure(temp/L"scripts",3);
    { std::ifstream f(temp/L"scripts/generated-reloads/3/config.js"); std::ostringstream content; content<<f.rdbuf();
      assert(content.str().find("error:")!=std::string::npos); }
    publishReload(temp,temp/L"scripts",4);
    assert(fs::exists(temp/L"scripts/generated-reloads/4/config.js"));
    std::cout<<"PASS hot reload immutable dependencies, preparation failure and recovery\n";
    fs::remove_all(temp/L"mods");
    iniTest(automatic,true);
    assert(config(temp,"./mods/").find("\"mods\":[]")!=std::string::npos);
    fs::remove_all(temp);
    auto layout=fs::temp_directory_path()/(L"pbz-layout-test-"+std::to_wstring(GetCurrentProcessId()));
    fs::create_directories(layout/L"ProjectPBZ/Content/JavaScript/PBZModLoader");
    fs::create_directories(layout/L"ProjectPBZ/Content/JavaScript/PBZModLoader");
    { std::ofstream f(layout/L"ProjectPBZ/Content/JavaScript/PBZModLoader/mods.ini"); f<<"fixture"; }
    { std::ofstream f(layout/L"ProjectPBZ/Content/JavaScript/PBZModLoader/bootstrap.js"); f<<"fixture"; }
    for(const auto& relative:{L"platform/steam/PBZ.exe",L"platform/wegame/PBZ.exe",L"ProjectPBZ/Binaries/Win64/PBZ.exe",L"PBZ.exe"})
        assert(findProject(layout/relative)==fs::canonical(layout/L"ProjectPBZ"));
    fs::remove(layout/L"ProjectPBZ/Content/JavaScript/PBZModLoader/mods.ini");
    bool missing=false; try { findProject(layout/L"platform/wegame/PBZ.exe"); } catch(const std::exception&) { missing=true; } assert(missing);
    fs::remove_all(layout);
    std::cout<<"PASS platform-independent project discovery and missing runtime rejection\n";
    std::cout<<"PASS MOD cache: nested dependencies, stale cleanup, source and loader preservation\n";
    std::cout<<"PASS native redirect, argv, counter, relocated flags, filtering, bounds, concurrency, ring wrap\n";
    std::cout<<"PASS native config: version required, auto discovery, switches, BOM rejection\n";
    std::cout<<"PASS automatic discovery: sorting, dependencies ignored, switches, removal, empty directory\n";
}
