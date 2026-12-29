// Same endpoints as bench/akhal. Set PORT, and GOMAXPROCS for the number of CPUs.
package main

import (
	"io"
	"os"
	"strconv"

	"github.com/gin-gonic/gin"
)

type item struct {
	ID     int      `json:"id"`
	Name   string   `json:"name"`
	Price  int      `json:"price"`
	Active bool     `json:"active"`
	Tags   []string `json:"tags"`
}

func sum(c *gin.Context) {
	a, e1 := strconv.ParseInt(c.Query("a"), 10, 64)
	b, e2 := strconv.ParseInt(c.Query("b"), 10, 64)
	var n int64
	var e3 error
	if c.Request.Method == "POST" {
		body, _ := io.ReadAll(c.Request.Body)
		n, e3 = strconv.ParseInt(string(body), 10, 64)
	}
	if e1 != nil || e2 != nil || e3 != nil {
		c.String(400, "bad number\n")
		return
	}
	c.String(200, strconv.FormatInt(a+b+n, 10))
}

func main() {
	gin.SetMode(gin.ReleaseMode)
	r := gin.New()
	r.Use(func(c *gin.Context) { c.Header("Server", "bench"); c.Next() })
	r.GET("/baseline11", sum)
	r.POST("/baseline11", sum)
	r.GET("/json/:count", func(c *gin.Context) {
		count, _ := strconv.Atoi(c.Param("count"))
		count = min(max(count, 0), 100)
		list := make([]item, 0, count)
		for i := 0; i < count; i++ {
			list = append(list, item{i, "item " + strconv.Itoa(i), i * 3, i%2 == 0, []string{"red", "fast"}})
		}
		c.JSON(200, gin.H{"items": list, "count": count})
	})
	r.Run(":" + os.Getenv("PORT"))
}
