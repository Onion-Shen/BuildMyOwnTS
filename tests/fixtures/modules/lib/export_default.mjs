export default class Widget {
  constructor() {
    this.kind = "widget";
  }
}

export const made = new Widget().kind;
