#include <mcap/mcap.hpp>
#include <rigtorp/SPSCQueue.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

struct E { uint32_t seq; uint64_t log_ns; char payload; };
constexpr std::array<E,4> events{{{1,300,'A'},{2,100,'B'},{3,100,'C'},{4,200,'D'}}};
using Order = mcap::ReadMessageOptions::ReadOrder;
static_assert(std::is_same_v<decltype(mcap::Message::sequence), uint32_t>);
static_assert(std::is_same_v<decltype(mcap::Message::logTime), uint64_t>);
void check(const mcap::Status& s) { if (!s.ok()) throw std::runtime_error(s.message); }
void expect(bool b,const char* msg) { if (!b) throw std::runtime_error(msg); }
void save(const char* path, bool indexed) {
  mcap::McapWriter writer;
  mcap::McapWriterOptions opt("");
  opt.compression=mcap::Compression::None;
  opt.noMessageIndex=!indexed;
  check(writer.open(path,opt));
  mcap::Channel ch("example","application/octet-stream",0);
  writer.addChannel(ch);
  rigtorp::SPSCQueue<E> q(4);
  std::jthread producer([&](){ for (auto e:events) q.push(e); });
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  for (const auto& ref : events) {
    E e{};
    while (!q.try_pop(e)) {
      expect(std::chrono::steady_clock::now()<deadline,"queue timeout");
      std::this_thread::yield();
    }
    expect(ref.seq==e.seq,"SPSC order");
    mcap::Message msg{};
    msg.sequence=e.seq;
    msg.channelId=ch.id;
    msg.logTime=msg.publishTime=e.log_ns;
    msg.dataSize=1;
    msg.data=reinterpret_cast<const std::byte*>(&e.payload);
    check(writer.write(msg));
  }
  producer.join();
  expect(q.front()==nullptr,"unexpected extra event");
  writer.close();
}
void read(const char* path, Order order, bool expectIndexError=false) {
  mcap::McapReader r;
  check(r.open(path));
  mcap::ReadMessageOptions opt;
  opt.readOrder=order;
  auto view=r.readMessages(opt);
  std::vector<uint32_t> seq;
  std::vector<uint64_t> ts;
  std::cout<<path<<(order==Order::FileOrder?" FileOrder":" LogTimeOrder")<<" (seq@log_ns/payload):";
  for (auto const& v:view) {
    auto const& m=v.message;
    auto const& ref=events.at(m.sequence-1);
    expect(m.logTime==ref.log_ns && m.dataSize==1 && char(*m.data)==ref.payload,"event mismatch");
    seq.push_back(m.sequence);
    ts.push_back(m.logTime);
    std::cout<<' '<<m.sequence<<'@'<<m.logTime<<'/'<<ref.payload;
  }
  std::cout<<std::endl;
  if (expectIndexError) {
    expect(!view.status().ok() && seq.empty() && view.status().message.find("no message indexes")!=std::string::npos,"missing index error not detected");
    std::cout<<"expected missing index diagnostic: "<<view.status().message<<std::endl;
    return;
  }
  check(view.status());
  const std::vector<uint32_t> input{1,2,3,4};
  expect(std::is_permutation(input.begin(),input.end(),seq.begin(),seq.end()),"dropped/duplicate events");
  if (order==Order::FileOrder) expect(seq==input,"FileOrder differs");
  else expect(seq!=input && std::is_sorted(ts.begin(),ts.end()),"LogTimeOrder not sorted");
}
int main() try {
  std::cout<<"MSC_FULL_VER="<<_MSC_FULL_VER<<" C++="<<__cplusplus<<" MCAP="<<MCAP_LIBRARY_VERSION
           <<" compression=none; SPSC producer/consumer; sequence=uint32_t logTime=uint64_t"<<std::endl;
  save("example.mcap",true);
  read("example.mcap",Order::FileOrder);
  read("example.mcap",Order::LogTimeOrder);
  save("noindex.mcap",false);
  read("noindex.mcap",Order::FileOrder);
  read("noindex.mcap",Order::LogTimeOrder,true);
  std::cout<<"PASS"<<std::endl;
  return 0;
} catch(const std::exception& e) {
  std::cerr<<"FAIL: "<<e.what()<<std::endl;
  return 1;
}
