module split_owner(input [63:0]a,input s,output reg [63:0]q);
assign q=a+8 'h x;
endmodule
