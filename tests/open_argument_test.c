#include "../src/open_argument.h"
#include <stdio.h>
#include <stdlib.h>

static int checks;
static void accept(const wchar_t *line,const wchar_t *expected,const char *name) {
    wchar_t out[4096];
    checks++;
    if(!open_argument_parse(line,out,4096)||wcscmp(out,expected)) { fprintf(stderr,"FAIL %s: expected accept\n",name); exit(1); }
}
static void reject(const wchar_t *line,const char *name) {
    wchar_t out[4096];
    checks++;
    if(open_argument_parse(line,out,4096)) { fprintf(stderr,"FAIL %s: expected reject, got %ls\n",name,out); exit(1); }
}

int main(void) {
    accept(L"\"C:\\Program Files\\Delta\\DeltaDownloader.exe\" --open magnet:?xt=urn:btih:ab",L"magnet:?xt=urn:btih:ab","plain magnet");
    accept(L"C:\\Delta\\d.exe --open \"magnet:?xt=urn:btih:ab&dn=x\"",L"magnet:?xt=urn:btih:ab&dn=x","quoted magnet, unquoted program");
    accept(L"\"d.exe\" --open \"C:\\My Files\\a b.torrent\"",L"C:\\My Files\\a b.torrent","quoted torrent path with spaces");
    accept(L"\"d.exe\" --open   \"magnet:?xt=urn:btih:ab\"  \r\n",L"magnet:?xt=urn:btih:ab","extra whitespace trimmed");
    accept(L"\"d.exe\" --open magnet:?dn=--open&xt=urn:btih:ab",L"magnet:?dn=--open&xt=urn:btih:ab","second --open inside link is data");
    reject(L"\"d.exe\" --open \"magnet:?xt=ab\" --state C:\\evil","quote then --state");
    reject(L"\"d.exe\" --open \"magnet:?xt=ab\" --state \"C:\\evil\"","quote, --state, quoted path");
    reject(L"\"d.exe\" --open magnet:?xt=ab\" --state \"C:\\evil","unbalanced quote in link");
    reject(L"\"d.exe\" --open \"magnet:?xt=ab\"x\"","inner quote");
    reject(L"\"d.exe\" --open","no link");
    reject(L"\"d.exe\" --open   ","blank link");
    reject(L"\"d.exe\" --open \"\"","empty quotes");
    reject(L"\"d.exe\" --open \"\"\"","quotes only");
    reject(L"\"d.exe\" --open magnet:?xt=a\x01" L"b","control character");
    reject(L"\"d.exe\" --open magnet:?xt=a\x7f","DEL");
    reject(L"\"d.exe\" --open magnet:?xt=a\nb","embedded newline");
    reject(L"\"d.exe\" --opened magnet:?xt=ab","token must match exactly");
    reject(L"\"d.exe\" --add magnet:?xt=ab","not open mode");
    reject(L"\"d.exe\" magnet:?xt=ab --open x","--open is not first");
    reject(L"","empty line");
    wchar_t *line=malloc(sizeof(wchar_t)*8200);
    if(!line)return 1;
    wcscpy(line,L"d.exe --open ");
    size_t base=wcslen(line);
    for(int length=4094;length<=4096;length++) {
        for(int i=0;i<length;i++)line[base+i]=L'a';
        line[base+length]=0;
        wchar_t out[4096];
        checks++;
        if(open_argument_parse(line,out,4096)!=(length<4096)) { fprintf(stderr,"FAIL length %d\n",length); return 1; }
    }
    free(line);
    wchar_t tiny[4];
    checks++;
    if(open_argument_parse(L"d.exe --open magnet:?xt=ab",tiny,4)) { fprintf(stderr,"FAIL small output buffer\n"); return 1; }
    printf("PASS %d --open parsing cases\n",checks);
    return 0;
}
