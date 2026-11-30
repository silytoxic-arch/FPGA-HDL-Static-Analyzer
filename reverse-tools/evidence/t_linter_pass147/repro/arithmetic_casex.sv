module state_probe(input [7:0] a,input s,output reg [7:0]q);
always @* casex(s) default:q=a+1'bx;endcase
endmodule
