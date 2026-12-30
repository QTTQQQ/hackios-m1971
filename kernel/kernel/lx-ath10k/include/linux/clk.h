#pragma once
struct device;
struct clk_bulk_data {
	const char *id;
};

int devm_clk_bulk_get_optional(struct device *dev, int count, struct clk_bulk_data *clocks);
int clk_bulk_prepare_enable(int count, struct clk_bulk_data *clocks);
void clk_bulk_disable_unprepare(int count, struct clk_bulk_data *clocks);
