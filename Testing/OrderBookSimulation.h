#pragma once

#include <random>

#include "eigen-5.0.0/unsupported/Eigen/CXX11/Tensor"
#include "gtest/gtest.h"
#include "OrderBook/order_book.h"
#include "Tracy.hpp"
#include "Greeks/BlackScholes.h"
#include "Greeks/Statistics.h"

class OrderBookSimulation : public ::testing::Test
{
protected:
    // Number of events in the simulation.
    static constexpr int N_events = 10000000;

protected:
    template <typename int_type = int>
    static int_type random_uniform_int(const int_type& min, const int_type& max)
    {
        static std::mt19937 gen;
        return std::uniform_int_distribution<int_type>(min, max)(gen);
    }
    template <typename fp_type = float>
    static fp_type random_uniform_fp(const fp_type& min, const fp_type& max)
    {
        static std::mt19937 gen;
        return std::uniform_real_distribution<fp_type>(min, max)(gen);
    }
    template <typename int_type = int>
    static int_type random_normal_int(const int_type& mean, const int_type& std_deviation)
    {
        static std::mt19937 gen;
        return static_cast<int_type>(std::normal_distribution(static_cast<float>(mean), static_cast<float>(std_deviation))(gen));
    }

protected:
    static bool random_action() { return random_uniform_int(0, 5); }
    static quantity_type random_quantity() { return random_uniform_int<quantity_type>(1, 100); }
    static price_type ask_price(const order_book& book, const price_type& fair_price, const price_type& spread)
    {
        const price_type best_ask = book.best_ask();
        if (best_ask == invalid_price)
            return fair_price + (spread / 2);
        else
            return std::min(best_ask + random_normal_int(1, 4), fair_price);
    }
    static price_type bid_price(const order_book& book, const price_type& fair_price, const price_type& spread)
    {
        const price_type best_bid = book.best_bid();
        if (best_bid == invalid_price)
            return fair_price - (spread / 2);
        else
            return std::max(best_bid - random_normal_int(1, 4), fair_price);
    }
};

TEST_F(OrderBookSimulation, Basic)
{
    // book_state state;
    std::vector<price_type> fair_prices;
    time_type timestamp = 0;

    // Initialise.
    matching_config m_config = {
        .market_orders_allowed = true,
        .cross_orders_allowed = true
    };
    market_config mk_config;
    order_book AAPL("AAPL");
    AAPL.set_matching_config(m_config);
    AAPL.set_market_config(mk_config);

    client client;
    price_type baseline_price = 100'00;
    price_type fair_price = baseline_price;
    price_type spread = 10;
    auto start_time = std::chrono::high_resolution_clock::now();

    // Perform actions.
    for (auto i = 0; i < N_events; ++i)
    {
#if TRACY_ENABLE == 1
        ZoneScopedN("loop");
#endif

        bool action;
        quantity_type quantity;
        {
#if TRACY_ENABLE == 1
            ZoneScopedN("generate sim. values");
#endif
            fair_price += random_normal_int(0, 1);
            fair_prices.push_back(fair_price);
            action = random_action();
            quantity = random_quantity();
        }

        if (action == 0)
        {
            if (random_uniform_int(0, 1) == 0)
                client.market_ask(AAPL, quantity, order_policy::GTC);
            else
                client.market_bid(AAPL, quantity, order_policy::GTC);
        }
        else
        {
            const auto n_orders = static_cast<float>(AAPL.resting_buy_order_count() + AAPL.resting_sell_order_count());
            const auto n_bids = static_cast<float>(AAPL.resting_buy_order_count());
            if (random_uniform_fp(0.0f, 1.0f) < n_bids / n_orders)
            {
                client.limit_ask(AAPL, 3 * quantity, ask_price(AAPL, fair_price, spread), order_policy::GTC);
            }
            else
                client.limit_bid(AAPL, 3 * quantity, bid_price(AAPL, fair_price, spread), order_policy::GTC);
        }
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    std::cout << "execution time: " << std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count() << "ms" << std::endl;

    // Post-simulation capture.
    std::vector<price_type> trade_prices;
    std::vector<time_type> trade_timestamps;
    price_type min_trade_price = std::numeric_limits<price_type>::max() - 1;
    price_type max_trade_price = 0;
    auto trades = AAPL.load_trades();
    for (const trade& trade : trades)
    {
        trade_prices.push_back(trade.price);
        trade_timestamps.push_back(trade.timestamp);
        min_trade_price = std::min(min_trade_price, trade.price);
        max_trade_price = std::max(max_trade_price, trade.price);
    }
    std::vector<price_type> best_asks, best_bids;
    std::vector<time_type> state_timestamps;
    auto states = AAPL.load_states();
    for (const auto& state : states)
    {
        best_asks.push_back(state.best_ask);
        best_bids.push_back(state.best_bid);
        state_timestamps.push_back(state.timestamp);
    }

    std::cout << "max: " << max_trade_price << ", min: " <<  min_trade_price << std::endl;

    black_scholes::config bs_config = {
        .stock_price_minimum = static_cast<float>(*std::ranges::min_element(trade_prices)),
        .stock_price_maximum = static_cast<float>(*std::ranges::max_element(trade_prices)),
        .stock_price_steps   = 30,
        .time_start          = 0.0f,
        .time_end            = 1.0f,
        .time_steps          = 1000
    };
    black_scholes::input bs_input = {
        .strike_price = 80'00.0f,
        .volatility = 0.02f,
        .interest_rate = 0.01f
    };
    black_scholes::solution bs_solution = black_scholes::explicit_scheme_solver(bs_input, bs_config);
    black_scholes::solution bs_solution_2 = black_scholes::crank_nicholson_solver(bs_input, bs_config);

    auto option_prices = [&](const float& t)
    {
        std::vector<float> v;
        v.reserve(trade_prices.size());
        for (size_t i = 0; i < trade_prices.size(); ++i)
            v.push_back(bs_solution_2(t, trade_prices[i]));

        return v;
    };

    {
        Eigen::VectorXf trade_prices_avg(trade_prices.size());
        constexpr size_t kernel_size = 1000;

        Eigen::Tensor<float, 1> trade_prices_input(trade_prices.size());
        for (size_t i = 0; i < trade_prices.size(); ++i)
            trade_prices_input(i) = static_cast<float>(trade_prices[i]);

        Eigen::Tensor<float, 1> kernel(kernel_size);
        for (size_t i = 0; i < kernel_size; ++i)
            kernel(i) = 1.0f / kernel_size;

        constexpr size_t pad_size = (kernel_size - 1 / 2);
        Eigen::array<std::pair<size_t, size_t>, 1> padding;
        padding[0] = { pad_size, pad_size };
        Eigen::Tensor<float, 1> trade_prices_input_padded = trade_prices_input.pad(padding, std::numeric_limits<float>::quiet_NaN());

        Eigen::array<size_t, 1> dims = { 0 };
        Eigen::Tensor<float, 1> trade_prices_output = trade_prices_input_padded.convolve(kernel, dims);
        for (size_t i = 0; i < trade_prices.size(); ++i)
            trade_prices_avg(i) = trade_prices_output(i);
    }

    // Visualise.
    vis::plotting::visualise vis;

    auto f0 = vis.new_frame("market sim");
    {
        f0.set_axis_labels("time $t$ (ns)", "price $P$ (GBP)");
        f0.set_legend_visible(true);

        vis::plotting::plot_2D<time_type, price_type> plot__trade_price;
        plot__trade_price.label = "trade price";
        plot__trade_price.x_values = trade_timestamps;
        plot__trade_price.y_values = trade_prices;
        f0.add(plot__trade_price);

        // vis::plotting::plot_2D<time_type, price_type> plot__best_asks;
        // plot__best_asks.label = "best ask";
        // plot__best_asks.x_values = state_timestamps;
        // plot__best_asks.y_values = best_asks;
        // f0.add(plot__best_asks);
        //
        // vis::plotting::plot_2D<time_type, price_type> plot__best_bids;
        // plot__best_bids.label = "best bid";
        // plot__best_bids.x_values = state_timestamps;
        // plot__best_bids.y_values = best_bids;
        // f0.add(plot__best_bids);

        // vis::plot_2D<float> plot__option_price_0;
        // plot__option_price_0.label = "option price $(t = 0)$";
        // plot__option_price_0.x_values = trade_timestamps;
        // plot__option_price_0.y_values = option_prices(0.0f);
        // vis.add(plot__option_price_0);
        //
        // vis::plot_2D<float> plot__option_price_1;
        // plot__option_price_1.label = "option price $(t = \\frac{1}{2})$";
        // plot__option_price_1.x_values = trade_timestamps;
        // plot__option_price_1.y_values = option_prices(5.0f);
        // vis.add(plot__option_price_1);

        // vis::plot_2D<float> plot__option_price_2;
        // plot__option_price_2.label = "option price $(t = 1)$";
        // plot__option_price_2.x_values = trade_timestamps;
        // plot__option_price_2.y_values = option_prices(10.0f);
        // vis.add(plot__option_price_2);
    }
    vis.add(f0);

    auto f1 = vis.new_frame("option surface (IS)");
    {
        f1.set_axis_labels("stock_price", "time", "option_price");

        vis::plotting::plot_3D<float> plot;
        plot.x_values = bs_solution_2.stock_price;
        plot.y_values = bs_solution_2.time;
        plot.z_values = bs_solution_2.option_price;
        plot.data_storage_order = vis::plotting::storage_order::column_major;
        f1.add(plot);
    }
    vis.add(f1);

    auto f2 = vis.new_frame("option surface (ES)");
    {
        f2.set_axis_labels("stock_price", "time", "option_price");

        vis::plotting::plot_3D<float> plot;
        plot.x_values = bs_solution.stock_price;
        plot.y_values = bs_solution.time;
        plot.z_values = bs_solution.option_price;
        plot.data_storage_order = vis::plotting::storage_order::column_major;
        f2.add(plot);
    }
    vis.add(f2);

    vis.run();

    // Visualise.
    // vis::visualise_plotting vis;
    // vis.begin_frame();
    // {
    //     vis.set_legend_visible(true);
    //     vis.set_axis_labels("event", R"(price (£))");
    //
    //     vis::plot_2D<uint32_t> plot_asks;
    //     plot_asks.label = "best ask";
    //     plot_asks.x_values = state.timestamps;
    //     plot_asks.y_values = state.best_asks;
    //     vis.add(plot_asks);
    //
    //     vis::plot_2D<uint32_t> plot_bids;
    //     plot_bids.label = "best bid";
    //     plot_bids.x_values = state.timestamps;
    //     plot_bids.y_values = state.best_bids;
    //     vis.add(plot_bids);
    //
    //     vis::plot_2D<uint32_t> plot_fair_prices;
    //     plot_fair_prices.label = "fair price";
    //     plot_fair_prices.x_values = state.timestamps;
    //     plot_fair_prices.y_values = fair_prices;
    //     vis.add(plot_fair_prices);
    //
    //     vis::plot_2D<uint32_t> plot_trade_prices;
    //     plot_trade_prices.label = "trade price";
    //     plot_trade_prices.x_values = state.timestamps;
    //     plot_trade_prices.y_values = state.trade_prices;
    //     vis.add(plot_trade_prices);
    // }
    // vis.end_frame();
    //
    // vis.begin_frame();
    // {
    //     vis::plot_2D<uint32_t> plot_spread;
    //     plot_spread.label = "spread";
    //     plot_spread.x_values = state.timestamps;
    //     plot_spread.y_values = state.spread;
    //     vis.add(plot_spread);
    // }
    // vis.end_frame();

    // vis.begin_frame();
    // {
    //     vis.set_legend_visible(true);
    //     vis.set_axis_labels("time", R"(price (£))");
    //
    //     vis::plot_2D<uint32_t> plot_trade_prices;
    //     plot_trade_prices.label = "trade price";
    //     plot_trade_prices.x_values = trade_timestamps;
    //     plot_trade_prices.y_values = trade_prices;
    //     vis.add(plot_trade_prices);
    // }
    // vis.end_frame();

    // vis.run();
}