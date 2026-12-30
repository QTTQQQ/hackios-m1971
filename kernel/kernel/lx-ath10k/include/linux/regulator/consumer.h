#pragma once
struct device;
struct regulator_bulk_data {
	const char *supply;
};

int devm_regulator_bulk_get(struct device *dev, int count, struct regulator_bulk_data *rails);
int regulator_bulk_enable(int count, struct regulator_bulk_data *rails);
int regulator_bulk_disable(int count, struct regulator_bulk_data *rails);
