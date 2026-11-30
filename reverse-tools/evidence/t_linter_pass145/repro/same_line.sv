module outer(input a,b,output y);middle u(.a(a),.b(b),.y(y));endmodule
module leaf(input a,output y);assign y=a;endmodule
module middle(input a,b,output y);
leaf u(.a(a),.y());
wire spare; assign y=a&b;
endmodule
