// SPDX-License-Identifier: MIT
#include "main/file_transfer_autodetect.h"
#include "main/file_transfer_protocol.h"
#include <assert.h>
#include <string>
#include <vector>
#include <algorithm>
#include <stdio.h>
#include <string.h>

static void emit(void *ctx, const uint8_t *data, size_t n) { ((std::string *)ctx)->append((const char *)data,n); }
struct raw_t { std::vector<uint8_t> input, output; size_t offset=0; uint64_t now=0; bool fail=false; };
static int rd(void *ctx,uint8_t *data,size_t n) { auto &c=*(raw_t*)ctx; n=std::min(n,c.input.size()-c.offset); memcpy(data,c.input.data()+c.offset,n); c.offset+=n; return (int)n; }
static bool tx(void *ctx,const uint8_t *data,size_t n) { auto &c=*(raw_t*)ctx; if(c.fail)return false; c.output.insert(c.output.end(),data,data+n);return true; }
static bool cancel(void*) { return false; }
static uint64_t now(void*ctx) { return ((raw_t*)ctx)->now; }
static void sleep(void*ctx,uint32_t ms) { ((raw_t*)ctx)->now+=ms; }
int main()
{
    const std::string header="**\x18" "B00000000000000";
    for(size_t split=0;split<=header.size();++split) {
        ft_auto_detector_t d;std::string replay;bool match=false;
        for(size_t i=0;i<split;++i)match=d.feed((uint8_t)header[i],true,&replay,emit);
        for(size_t i=split;i<header.size();++i)match=d.feed((uint8_t)header[i],true,&replay,emit);
        assert(match && replay.empty() && d.header_size()==18);
        d.reset();
    }
    for(const std::string &s:{std::string("ordinary * text"),std::string("***hello"),std::string("**\x18" "B00000000000001"),std::string("**\x18" "B0100000023be50"),std::string("**\x18" "B0000")}) {
        ft_auto_detector_t d;std::string replay;
        for(uint8_t b:s) { assert(!d.feed(b,true,&replay,emit)); }
        d.flush(&replay,emit);assert(replay==s);
    }
    ft_auto_detector_t d;std::string replay;
    for(uint8_t b:header) { assert(!d.feed(b,false,&replay,emit)); }
    assert(replay==header);
    raw_t raw;for(unsigned i=0;i<256;++i)raw.input.push_back((uint8_t)i);raw.input.push_back(0);raw.input.push_back(0x1a);
    ft_io_t io;io.context=&raw;io.read_file=rd;io.write_bytes=tx;io.cancelled=cancel;io.now_ms=now;io.sleep_ms=sleep;
    ft_request_t request;request.protocol=ft_protocol_t::PLAIN;request.plain_bytes_per_second=1024;
    const auto result=ft_run_plain(request,io,raw.input.size());assert(result.success && !result.saved && raw.output==raw.input);
    raw.offset=0;raw.output.clear();raw.fail=true;assert(!ft_run_plain(request,io,raw.input.size()).success && raw.output.empty());
    request.direction=ft_direction_t::RECEIVE;assert(!ft_run_plain(request,io,0).success);
    puts("file_transfer_core_test: passed");
}
