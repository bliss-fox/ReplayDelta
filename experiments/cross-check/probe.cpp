// Same synthetic file, two reader orders. No time sorting outside MCAP.
// All order fields are encoded in the payload. All prices are integer ticks.
#include <mcap/mcap.hpp>
#include <simple/simple_order_book.h>
#include <array>
#include <deque>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using liquibook::simple::SimpleOrder;
using liquibook::simple::SimpleOrderBook;
using ReadOrder = mcap::ReadMessageOptions::ReadOrder;
constexpr char path[]="cross.mcap";

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}
void check(const mcap::Status& s) {
  if (!s.ok()) throw std::runtime_error(s.message);
}
void record() {
  struct Input { uint32_t seq; uint64_t log_ns; std::string fields; };
  const std::array<Input,4> inputs{{
    {1,300,"A buy 100 10"}, {2,100,"B buy 100 10"},
    {3,400,"S1 sell 100 10"}, {4,500,"S2 sell 100 10"}
  }};
  mcap::McapWriter writer;
  mcap::McapWriterOptions options("");
  options.compression=mcap::Compression::None;
  options.noMessageIndex=false;
  options.noChunkIndex=false;
  check(writer.open(path,options));
  mcap::Channel channel("example/orders","text/plain",0);
  writer.addChannel(channel);
  for (const auto& input: inputs) {
    mcap::Message msg{};
    msg.channelId=channel.id;
    msg.sequence=input.seq;
    msg.logTime=msg.publishTime=input.log_ns;
    msg.dataSize=input.fields.size();
    msg.data=reinterpret_cast<const std::byte*>(input.fields.data());
    check(writer.write(msg));
  }
  writer.close();
}
struct Order : SimpleOrder {
  std::string id;
  Order(std::string name,bool buy,uint64_t px,uint64_t sz)
      : SimpleOrder(buy,px,sz), id(std::move(name)) {}
};
struct Result {
  std::vector<std::string> inputs;
  std::vector<std::string> trades;
};
struct Book final : SimpleOrderBook<> {
  Result result;
  void perform_callback(SimpleCallback& cb) override {
    if (cb.type==SimpleCallback::cb_order_fill) {
      auto* maker=static_cast<Order*>(cb.matched_order);
      auto* taker=static_cast<Order*>(cb.order);
      result.trades.push_back(taker->id+"->"+maker->id+"("+std::to_string(cb.quantity)
                              +"@"+std::to_string(cb.price)+")");
    }
    SimpleOrderBook<>::perform_callback(cb);
  }
};
Result replay(ReadOrder order) {
  std::deque<Order> orders; // stable pointers; outlives the order book
  Book book;
  mcap::McapReader reader;
  check(reader.open(path));
  mcap::ReadMessageOptions options;
  options.readOrder=order;
  auto view=reader.readMessages(options);
  for (const auto& item: view) {
    const auto& msg=item.message;
    std::istringstream payload(std::string(reinterpret_cast<const char*>(msg.data),msg.dataSize));
    std::string id, side, trailing;
    uint64_t price=0, qty=0;
    require(bool(payload>>id>>side>>price>>qty) && !(payload>>trailing)
            && (side=="buy" || side=="sell") && price==100 && qty==10, "bad order");
    book.result.inputs.push_back(id+"#"+std::to_string(msg.sequence)+"@"+std::to_string(msg.logTime));
    auto& live=orders.emplace_back(id,side=="buy",price,qty);
    book.add(&live);
  }
  check(view.status());
  require(orders.size()==4 && book.result.trades.size()==2,"bad event/trade count");
  for (const auto& o:orders) require(o.filled_qty()==10,"incomplete order");
  require(book.bids().empty() && book.asks().empty(),"nonempty final book");
  std::cout<<(order==ReadOrder::FileOrder?"FileOrder":"LogTimeOrder")<<" inputs(id#seq@log_ns):";
  for (const auto& e:book.result.inputs) std::cout<<" "<<e;
  std::cout<<" | trades(taker->maker):";
  for (const auto& t:book.result.trades) std::cout<<" "<<t;
  std::cout<<" | final_bids="<<book.bids().size()<<" final_asks="<<book.asks().size()<<'\n';
  return book.result;
}
void first_difference(const char* label,const std::vector<std::string>& file,
                      const std::vector<std::string>& time) {
  require(file.size()==time.size(),"bad comparison length");
  size_t i=0;
  while(i<file.size() && file[i]==time[i]) ++i;
  require(i<file.size() && i==0,"unexpected first difference");
  std::cout<<"first_"<<label<<"_difference position="<<i+1
           <<" FileOrder="<<file[i]<<" LogTimeOrder="<<time[i]<<'\n';
}
int main() try {
  record();
  std::cout<<"cross.mcap | synthetic | one indexed, uncompressed file; two independent books\n";
  auto f=replay(ReadOrder::FileOrder);
  auto t=replay(ReadOrder::LogTimeOrder);
  using Strings=std::vector<std::string>;
  require(f.inputs==Strings{"A#1@300","B#2@100","S1#3@400","S2#4@500"},"file input order");
  require(t.inputs==Strings{"B#2@100","A#1@300","S1#3@400","S2#4@500"},"time input order");
  require(f.trades==Strings{"S1->A(10@100)","S2->B(10@100)"},"file maker order");
  require(t.trades==Strings{"S1->B(10@100)","S2->A(10@100)"},"time maker order");
  first_difference("input",f.inputs,t.inputs);
  first_difference("trade",f.trades,t.trades);
  std::cout<<"PASS: same file, different input order, different fills, same empty final book.\n";
  return 0;
} catch(const std::exception& e) {
  std::cerr<<"FAIL: "<<e.what()<<'\n';
  return 1;
}
