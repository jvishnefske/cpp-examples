// An actor owns its state; messages are handled one at a time, so the state
// needs no locks. `send` queues a message, `call` waits for the answer.
//
// Replaces the old actorReturningVoid example.
#include "weave/weave.hpp"

#include <exception>
#include <format>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

namespace {

struct Deposit {
    long cents;
};
struct Withdraw {
    long cents;
};
struct Balance {};
using Command = std::variant<Deposit, Withdraw, Balance>;

struct Account {
    long cents = 0;
    std::vector<std::string> history;
};

// Every command answers with the balance after it. A withdrawal that would
// overdraw throws; the caller gets the exception and the actor carries on.
long handle(Account &account, Command command) {
    std::visit(weave::overloaded{
                   [&account](Deposit d) {
                       account.cents += d.cents;
                       account.history.push_back("deposit " + std::to_string(d.cents));
                   },
                   [&account](Withdraw w) {
                       if (w.cents > account.cents) {
                           throw std::domain_error("insufficient funds");
                       }
                       account.cents -= w.cents;
                       account.history.push_back("withdraw " + std::to_string(w.cents));
                   },
                   [](Balance) {
                       // Read-only.
                   },
               },
               command);
    return account.cents;
}

weave::Task<long> customer(weave::Address<Command, long> account, int visits) {
    for (int i = 0; i < visits; ++i) {
        (void)co_await account.send(Deposit{100});
    }
    co_return co_await account.call(Balance{});
}

weave::Task<int> run(weave::Address<Command, long> account) {
    std::vector<weave::Task<long>> customers;
    customers.reserve(10);
    for (int i = 0; i < 10; ++i) {
        customers.push_back(customer(account, 100));
    }
    (void)co_await weave::when_all(std::move(customers));

    const long balance = co_await account.call(Balance{});
    std::cout << std::format("balance after 1000 deposits from 10 customers: {} cents\n", balance);

    bool refused = false;
    try {
        (void)co_await account.call(Withdraw{balance + 1});
    } catch (const std::domain_error &e) {
        refused = true;
        std::cout << std::format("overdraft refused: {}\n", e.what());
    }
    const long after = co_await account.call(Withdraw{balance});
    co_return (balance == 100000 && refused && after == 0) ? 0 : 1;
}

} // namespace

namespace {

int program() {
    weave::Runtime runtime;
    auto account = weave::spawn<Command>(runtime, Account{}, handle);
    return runtime.block_on(run(account));
}

} // namespace

int main() {
    try {
        return program();
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << '\n';
    } catch (...) {
        std::cerr << "error: unknown exception\n";
    }
    return 1;
}
