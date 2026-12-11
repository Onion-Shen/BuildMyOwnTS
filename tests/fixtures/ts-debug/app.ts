function double(value: number): number {
  const result = value * 2;
  return result;
}

let items: number[] = [1, 2, 3];
let total = 0;
for (const item of items) {
  total += double(item);
}
let summary = items.join("-") + ":" + total;
