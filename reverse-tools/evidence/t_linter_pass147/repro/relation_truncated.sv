module state_probe(input [7:0] a,input s,output reg [7:0]q);
always @* if(a<1'bx0)q=0;else q=a;
endmodule
