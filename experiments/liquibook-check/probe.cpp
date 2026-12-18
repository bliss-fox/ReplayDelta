// Synthetic tests. Only integer prices, single book, limit orders and cancel.
#include <simple/simple_order_book.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using liquibook::simple::SimpleOrder;
using liquibook::simple::SimpleOrderBook;
using namespace liquibook::simple;
using namespace liquibook::book;

void check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

struct ProbeBook final : SimpleOrderBook<> {
  struct Trade { SimpleOrder* incoming; SimpleOrder* resting; Price price; Quantity qty; };
  std::vector<Trade> trades;
  void perform_callback(SimpleCallback& cb) override {
    if (cb.type == SimpleCallback::cb_order_fill) {
      trades.push_back({cb.order, cb.matched_order, cb.price, cb.quantity});
    }
    SimpleOrderBook<>::perform_callback(cb);
  }
  bool empty_book() const { return bids().empty() && asks().empty(); }
};

std::string run_fifo(bool reverse) {
  SimpleOrder a(true,100,10), b(true,100,10), s1(false,100,10), s2(false,100,10);
  ProbeBook book;
  auto* first = reverse ? &b : &a;
  auto* second = reverse ? &a : &b;
  check(!book.add(first) && !book.add(second), "unexpected match on buy");
  check(book.bids().size()==2 && book.asks().empty(), "initial bids");
  check(book.add(&s1) && book.trades.size()==1, "expected first trade");
  check(first->filled_qty()==10 && second->filled_qty()==0 && s1.filled_qty()==10, "first fill");
  check(book.bids().size()==1 && book.asks().empty(), "one bid expected");
  check(book.add(&s2) && book.trades.size()==2, "expected second trade");
  check(second->filled_qty()==10 && s2.filled_qty()==10, "second fill");
  check(book.empty_book(), "final book should be empty");
  std::string path;
  for (std::size_t i=0; i<2; ++i) {
    auto& t=book.trades[i];
    check(t.incoming==(i==0 ? &s1 : &s2) && t.resting==(i==0 ? first : second), "maker/taker");
    check(t.price==100 && t.qty==10, "trade price/size");
    path += t.resting==&a ? 'A' : 'B';
  }
  std::cout<<"buy_order="<<(reverse?"BA":"AB")<<" S1->"<<path[0]<<" S2->"<<path[1]
           <<" each=10@100 final_bids="<<book.bids().size()<<" final_asks="<<book.asks().size()<<'\n';
  return path;
}

void partial_cancel() {
  SimpleOrder a(true,100,10), sell(false,100,4), late(false,100,6);
  ProbeBook book;
  check(!book.add(&a) && book.add(&sell), "partial fill missing");
  check(a.filled_qty()==4 && a.open_qty()==6 && book.bids().size()==1, "partial size");
  book.cancel(&a);
  check(a.state()==os_cancelled && a.filled_qty()==4 && book.empty_book(), "cancelled status/book");
  std::cout<<"partial buy=10 sold=4 remaining_before_cancel=6 cancelled=true"
           <<" post_cancel_SimpleOrder.open_qty="<<a.open_qty()
           <<" final_bids="<<book.bids().size()<<" final_asks="<<book.asks().size()<<'\n';
  check(!book.add(&late) && late.filled_qty()==0 && a.filled_qty()==4 &&
        book.trades.size()==1 && book.asks().size()==1 && book.bids().empty(), "matched cancelled order");
  std::cout<<"post_cancel late_sell=6 matched=0 resting_asks="<<book.asks().size()<<'\n';
}

int main() try {
#ifdef _MSC_FULL_VER
  std::cout<<"MSC_FULL_VER="<<_MSC_FULL_VER<<" ";
#endif
  std::cout<<"C++="<<__cplusplus<<" Liquibook header="<<liquibook::Version::MAJOR<<"."
           <<liquibook::Version::MINOR<<"."<<liquibook::Version::PATCH<<'\n';
  auto ab=run_fifo(false);
  auto ba=run_fifo(true);
  check(ab=="AB" && ba=="BA", "FIFO comparison");
  partial_cancel();
  std::cout<<"PASS\n";
  return 0;
} catch(const std::exception& e) {
  std::cout<<"FAIL: "<<e.what()<<std::endl;
  return 1;
}
