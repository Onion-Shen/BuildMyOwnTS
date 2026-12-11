import { b } from "./cycle_b.mjs";

export function a() {
  return "a";
}

console.log("a sees", typeof b, b());
