module split_owner(input [63:0]a,input s,output reg [63:0]q);
always @* case(s)
default:q=8'hx;
endcase
endmodule
