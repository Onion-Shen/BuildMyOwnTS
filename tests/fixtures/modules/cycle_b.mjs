import { a } from "./cycle_a.mjs";

export function b() {
  return typeof a === "function" ? "b+a" : "b";
}

console.log("b sees", typeof a);
